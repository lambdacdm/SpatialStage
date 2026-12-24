#include "dsp/fft_wrapper.h"

#include <cstring>

#include "pffft.h"

namespace spatial {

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

}  // namespace spatial
