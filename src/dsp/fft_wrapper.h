#pragma once

#include <cstddef>

struct PFFFT_Setup;

namespace spatial {

// Zero-RT-allocation 32/16-byte aligned float buffer backed by pffft_aligned_malloc.
// Call allocate() ONLY in prepare(); call zero() in reset().
class AlignedFloatBuf {
public:
    AlignedFloatBuf() = default;
    ~AlignedFloatBuf();

    AlignedFloatBuf(const AlignedFloatBuf&) = delete;
    AlignedFloatBuf& operator=(const AlignedFloatBuf&) = delete;

    void allocate(size_t count);
    void release() noexcept;
    void zero() noexcept;

    float* data() noexcept { return ptr_; }
    const float* data() const noexcept { return ptr_; }
    size_t size() const noexcept { return size_; }

    float& operator[](size_t i) noexcept { return ptr_[i]; }
    const float& operator[](size_t i) const noexcept { return ptr_[i]; }

private:
    float* ptr_ = nullptr;
    size_t size_ = 0;
    size_t cap_ = 0;
};

// Zero-allocation SIMD real FFT wrapper around PFFFT (compiled with AVX2 dispatch via OBR).
// Ordered real spectrum format:
//   spec[0]       = DC (real)
//   spec[1]       = Nyquist (real)
//   spec[2*k]     = Re(bin k), k = 1 .. N/2 - 1
//   spec[2*k + 1] = Im(bin k), k = 1 .. N/2 - 1
class RealFFT {
public:
    RealFFT() = default;
    ~RealFFT();

    RealFFT(const RealFFT&) = delete;
    RealFFT& operator=(const RealFFT&) = delete;

    void prepare(int fftSize);
    int size() const noexcept { return size_; }
    static int simdSize() noexcept;

    void forward(const float* timeIn, float* specOut) noexcept;
    // Normalized inverse (divides by N so forward -> inverse = identity).
    void inverse(const float* specIn, float* timeOut) noexcept;

    // Zero-copy unordered PFFFT transforms on aligned buffers (length = size_).
    // inverseUnorderedAligned is UNSCALED (caller folds 1/N into synthesis window!).
    void forwardUnorderedAligned(const float* timeInAligned, float* specOutAligned) noexcept;
    void inverseUnorderedAligned(const float* specInAligned, float* timeOutAligned) noexcept;
    void convolveAccumulateUnorderedAligned(const float* aAligned, const float* bAligned,
                                            float* accAligned, float scale) noexcept;

    // Fused dual-ear unscaled complex MAC for PFFFT unordered real spectra (reads X once, uses 256-bit AVX2+FMA
    // when available; caller applies scaleUnorderedDualEarAligned(accL, accR, 1.0f/N) ONCE before IFFT).
    void convolveAccumulateDualEarUnorderedAligned(const float* xAligned,
                                                   const float* kLAligned, const float* kRAligned,
                                                   float* accLAligned, float* accRAligned) noexcept;
    void convolveAccumulateDualEar2xUnorderedAligned(const float* x0Aligned,
                                                     const float* kL0Aligned, const float* kR0Aligned,
                                                     const float* x1Aligned,
                                                     const float* kL1Aligned, const float* kR1Aligned,
                                                     float* accLAligned, float* accRAligned) noexcept;
    void scaleUnorderedDualEarAligned(float* accLAligned, float* accRAligned, float scale) noexcept;

    // Prepare-time helper: permutes an ordered real spectrum array (length = size_) into
    // PFFFT's native unordered layout safely via internal aligned non-aliasing scratch.
    void reorderBackward(const float* orderedIn, float* unorderedOut) noexcept;

private:
    void release() noexcept;

    int size_ = 0;
    float invSize_ = 0.0f;
    PFFFT_Setup* setup_ = nullptr;
    float* work_ = nullptr;
    float* tmpIn_ = nullptr;
    float* tmpOut_ = nullptr;
};

}  // namespace spatial
