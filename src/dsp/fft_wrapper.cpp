#include "dsp/fft_wrapper.h"
#include "dsp/upmixer_widestage_3oa_kernels.h"

#include <cstdint>
#include <cstring>

#if SPATIALSTAGE_HAS_X86_AVX2_KERNEL
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

#include "pffft.h"

namespace spatial {

namespace {
#if SPATIALSTAGE_HAS_X86_AVX2_KERNEL
bool detectFftAvx2Fma() noexcept {
    int r[4] = {};
#if defined(_MSC_VER)
    __cpuid(r, 0);
    if (r[0] < 7) return false;
    __cpuid(r, 1);
    const uint32_t ecx1 = static_cast<uint32_t>(r[2]);
    const bool hasLeaf1 = ((ecx1 & (1u << 20)) != 0) &&
                          ((ecx1 & (1u << 23)) != 0) &&
                          ((ecx1 & (1u << 27)) != 0) &&
                          ((ecx1 & (1u << 28)) != 0) &&
                          ((ecx1 & (1u << 12)) != 0);
    if (!hasLeaf1) return false;
    if ((_xgetbv(0) & 0x6ull) != 0x6ull) return false;
    __cpuidex(r, 7, 0);
    const uint32_t ebx7 = static_cast<uint32_t>(r[1]);
    return ((ebx7 & (1u << 3)) != 0) && ((ebx7 & (1u << 5)) != 0) && ((ebx7 & (1u << 8)) != 0);
#else
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (!__get_cpuid(0, &eax, &ebx, &ecx, &edx) || eax < 7) return false;
    if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx)) return false;
    const bool hasLeaf1 = ((ecx & (1u << 20)) != 0) && ((ecx & (1u << 23)) != 0) &&
                          ((ecx & (1u << 27)) != 0) && ((ecx & (1u << 28)) != 0) && ((ecx & (1u << 12)) != 0);
    if (!hasLeaf1) return false;
    unsigned int xlo = 0, xhi = 0;
    __asm__ __volatile__("xgetbv" : "=a"(xlo), "=d"(xhi) : "c"(0));
    if ((xlo & 0x6u) != 0x6u) return false;
    __cpuid_count(7, 0, eax, ebx, ecx, edx);
    return ((ebx & (1u << 3)) != 0) && ((ebx & (1u << 5)) != 0) && ((ebx & (1u << 8)) != 0);
#endif
}
#else
bool detectFftAvx2Fma() noexcept { return false; }
#endif

bool fftUseAvx2Fma() noexcept {
    static const bool s_avx2 = detectFftAvx2Fma();
    return s_avx2;
}

void pffftDualEarMac1ScalarSimd4(const float* x, const float* kL, const float* kR,
                                 float* accL, float* accR, int n) noexcept {
    const float oldL0 = accL[0], oldL4 = accL[4];
    const float oldR0 = accR[0], oldR4 = accR[4];
    for (int i = 0; i < n; i += 8) {
        for (int lane = 0; lane < 4; ++lane) {
            const float xr = x[i + lane];
            const float xi = x[i + 4 + lane];
            const float klr = kL[i + lane], kli = kL[i + 4 + lane];
            const float krr = kR[i + lane], kri = kR[i + 4 + lane];
            accL[i + lane]     += xr * klr - xi * kli;
            accL[i + 4 + lane] += xr * kli + xi * klr;
            accR[i + lane]     += xr * krr - xi * kri;
            accR[i + 4 + lane] += xr * kri + xi * krr;
        }
    }
    accL[0] = oldL0 + x[0] * kL[0];
    accL[4] = oldL4 + x[4] * kL[4];
    accR[0] = oldR0 + x[0] * kR[0];
    accR[4] = oldR4 + x[4] * kR[4];
}
}  // namespace

AlignedFloatBuf::~AlignedFloatBuf() {
    release();
}

void AlignedFloatBuf::release() noexcept {
    if (ptr_) {
        pffft_aligned_free(ptr_);
        ptr_ = nullptr;
    }
    size_ = 0;
    cap_ = 0;
}

void AlignedFloatBuf::allocate(size_t count) {
    if (count == 0) {
        size_ = 0;
        return;
    }
    // Round capacity up to a multiple of 8 floats (32 bytes) for safe AVX2 tail loads.
    const size_t allocCount = (count + 7u) & ~size_t(7u);
    if (allocCount > cap_) {
        release();
        ptr_ = static_cast<float*>(pffft_aligned_malloc(sizeof(float) * allocCount));
        cap_ = ptr_ ? allocCount : 0;
    }
    size_ = ptr_ ? count : 0;
    if (ptr_ && cap_ > 0) {
        std::memset(ptr_, 0, sizeof(float) * cap_);
    }
}

void AlignedFloatBuf::zero() noexcept {
    if (ptr_ && cap_ > 0) {
        std::memset(ptr_, 0, sizeof(float) * cap_);
    }
}

RealFFT::~RealFFT() {
    release();
}

void RealFFT::release() noexcept {
    if (setup_) { pffft_destroy_setup(setup_); setup_ = nullptr; }
    if (work_)  { pffft_aligned_free(work_);   work_ = nullptr; }
    if (tmpIn_) { pffft_aligned_free(tmpIn_);  tmpIn_ = nullptr; }
    if (tmpOut_){ pffft_aligned_free(tmpOut_); tmpOut_ = nullptr; }
    size_ = 0;
    invSize_ = 0.0f;
}

int RealFFT::simdSize() noexcept {
    return pffft_simd_size();
}

void RealFFT::prepare(int fftSize) {
    if (fftSize == size_ && setup_ != nullptr) return;
    release();
    size_ = fftSize;
    invSize_ = 1.0f / static_cast<float>(fftSize);
    setup_ = pffft_new_setup(fftSize, PFFFT_REAL);
    work_  = static_cast<float*>(pffft_aligned_malloc(sizeof(float) * static_cast<size_t>(fftSize)));
    tmpIn_ = static_cast<float*>(pffft_aligned_malloc(sizeof(float) * static_cast<size_t>(fftSize)));
    tmpOut_= static_cast<float*>(pffft_aligned_malloc(sizeof(float) * static_cast<size_t>(fftSize)));
}

void RealFFT::forward(const float* timeIn, float* specOut) noexcept {
    std::memcpy(tmpIn_, timeIn, sizeof(float) * static_cast<size_t>(size_));
    pffft_transform_ordered(setup_, tmpIn_, tmpOut_, work_, PFFFT_FORWARD);
    std::memcpy(specOut, tmpOut_, sizeof(float) * static_cast<size_t>(size_));
}

void RealFFT::inverse(const float* specIn, float* timeOut) noexcept {
    std::memcpy(tmpIn_, specIn, sizeof(float) * static_cast<size_t>(size_));
    pffft_transform_ordered(setup_, tmpIn_, tmpOut_, work_, PFFFT_BACKWARD);
    const float s = invSize_;
    for (int i = 0; i < size_; ++i) {
        timeOut[i] = tmpOut_[i] * s;
    }
}

void RealFFT::forwardUnorderedAligned(const float* timeInAligned, float* specOutAligned) noexcept {
    pffft_transform(setup_, timeInAligned, specOutAligned, work_, PFFFT_FORWARD);
}

void RealFFT::inverseUnorderedAligned(const float* specInAligned, float* timeOutAligned) noexcept {
    pffft_transform(setup_, specInAligned, timeOutAligned, work_, PFFFT_BACKWARD);
}

void RealFFT::convolveAccumulateUnorderedAligned(const float* aAligned, const float* bAligned,
                                                 float* accAligned, float scale) noexcept {
    pffft_zconvolve_accumulate(setup_, aAligned, bAligned, accAligned, scale);
}

void RealFFT::convolveAccumulateDualEarUnorderedAligned(const float* xAligned,
                                                        const float* kLAligned, const float* kRAligned,
                                                        float* accLAligned, float* accRAligned) noexcept {
    if (simdSize() == 4 && size_ >= 32 && (size_ & 15) == 0) {
#if SPATIALSTAGE_HAS_X86_AVX2_KERNEL
        if (fftUseAvx2Fma()) {
            pffftDualEarMac1Avx2(xAligned, kLAligned, kRAligned, accLAligned, accRAligned, size_);
            return;
        }
#endif
        pffftDualEarMac1ScalarSimd4(xAligned, kLAligned, kRAligned, accLAligned, accRAligned, size_);
        return;
    }
    pffft_zconvolve_accumulate(setup_, xAligned, kLAligned, accLAligned, 1.0f);
    pffft_zconvolve_accumulate(setup_, xAligned, kRAligned, accRAligned, 1.0f);
}

void RealFFT::convolveAccumulateDualEar2xUnorderedAligned(const float* x0Aligned,
                                                          const float* kL0Aligned, const float* kR0Aligned,
                                                          const float* x1Aligned,
                                                          const float* kL1Aligned, const float* kR1Aligned,
                                                          float* accLAligned, float* accRAligned) noexcept {
    if (simdSize() == 4 && size_ >= 32 && (size_ & 15) == 0) {
#if SPATIALSTAGE_HAS_X86_AVX2_KERNEL
        if (fftUseAvx2Fma()) {
            pffftDualEarMac2Avx2(x0Aligned, kL0Aligned, kR0Aligned,
                                 x1Aligned, kL1Aligned, kR1Aligned,
                                 accLAligned, accRAligned, size_);
            return;
        }
#endif
        pffftDualEarMac1ScalarSimd4(x0Aligned, kL0Aligned, kR0Aligned, accLAligned, accRAligned, size_);
        pffftDualEarMac1ScalarSimd4(x1Aligned, kL1Aligned, kR1Aligned, accLAligned, accRAligned, size_);
        return;
    }
    pffft_zconvolve_accumulate(setup_, x0Aligned, kL0Aligned, accLAligned, 1.0f);
    pffft_zconvolve_accumulate(setup_, x0Aligned, kR0Aligned, accRAligned, 1.0f);
    pffft_zconvolve_accumulate(setup_, x1Aligned, kL1Aligned, accLAligned, 1.0f);
    pffft_zconvolve_accumulate(setup_, x1Aligned, kR1Aligned, accRAligned, 1.0f);
}

void RealFFT::scaleUnorderedDualEarAligned(float* accLAligned, float* accRAligned, float scale) noexcept {
#if SPATIALSTAGE_HAS_X86_AVX2_KERNEL
    if (fftUseAvx2Fma() && (size_ & 15) == 0) {
        pffftScaleDualEarAvx2(accLAligned, accRAligned, scale, size_);
        return;
    }
#endif
    for (int i = 0; i < size_; ++i) {
        accLAligned[i] *= scale;
        accRAligned[i] *= scale;
    }
}

void RealFFT::reorderBackward(const float* orderedIn, float* unorderedOut) noexcept {
    if (!setup_ || !orderedIn || !unorderedOut) return;
    const size_t bytes = sizeof(float) * static_cast<size_t>(size_);
    std::memcpy(tmpIn_, orderedIn, bytes);
    pffft_zreorder(setup_, tmpIn_, tmpOut_, PFFFT_BACKWARD);
    std::memcpy(unorderedOut, tmpOut_, bytes);
}

}  // namespace spatial
