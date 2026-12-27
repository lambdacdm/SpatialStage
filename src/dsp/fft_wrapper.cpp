#include "dsp/fft_wrapper.h"

#include <cstring>

#include "pffft.h"

namespace spatial {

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

void RealFFT::reorderBackward(const float* orderedIn, float* unorderedOut) noexcept {
    if (!setup_ || !orderedIn || !unorderedOut) return;
    const size_t bytes = sizeof(float) * static_cast<size_t>(size_);
    std::memcpy(tmpIn_, orderedIn, bytes);
    pffft_zreorder(setup_, tmpIn_, tmpOut_, PFFFT_BACKWARD);
    std::memcpy(unorderedOut, tmpOut_, bytes);
}

}  // namespace spatial
