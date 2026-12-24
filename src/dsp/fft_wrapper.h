#pragma once

struct PFFFT_Setup;

namespace spatial {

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

    void forward(const float* timeIn, float* specOut) noexcept;
    // Normalized inverse (divides by N so forward -> inverse = identity).
    void inverse(const float* specIn, float* timeOut) noexcept;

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
