#include "dsp/obr_pool.h"

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "obr/ambisonic_binaural_decoder/resampler.h"
#include "obr/ambisonic_binaural_decoder/sh_hrir_creator.h"
#include "obr/ambisonic_encoder/ambisonic_encoder.h"
#include "obr/renderer/audio_element_type.h"

namespace spatial {

bool Obr3OAPool::prepare(int sampleRate, int blockSize) {
    if (sampleRate < 22050 || sampleRate > 192000 || blockSize < 1) return false;
    if (!obr::Resampler::AreSampleRatesSupported(48000, sampleRate) && sampleRate != 48000) {
        return false;
    }

    sampleRate_ = sampleRate;
    blockSize_ = blockSize;

    fftManager_ = std::make_unique<obr::FftManager>(static_cast<size_t>(blockSize_));
    shInBuf_ = obr::AudioBuffer(static_cast<size_t>(kNumSH), static_cast<size_t>(blockSize_));
    binOutBuf_ = obr::AudioBuffer(2, static_cast<size_t>(blockSize_));

    // RoomProfile enum order: 0=Ambient, 1=Direct, 2=Reverberant
    if (!buildDecoder(static_cast<int>(RoomProfile::Ambient),     "3OAAmbient"))     return false;
    if (!buildDecoder(static_cast<int>(RoomProfile::Direct),      "3OADirect"))      return false;
    if (!buildDecoder(static_cast<int>(RoomProfile::Reverberant), "3OAReverberant")) return false;

    buildEncodingMatrices();
    measureDirectPeakDelay();
    clearAllStates();
    return true;
}

bool Obr3OAPool::buildDecoder(int idx, const char* assetPrefix) {
    obr::Resampler resampler;
    std::string leftName  = std::string(assetPrefix) + "L";
    std::string rightName = std::string(assetPrefix) + "R";

    auto shL = obr::CreateShHrirsFromAssets(leftName, sampleRate_, &resampler);
    auto shR = obr::CreateShHrirsFromAssets(rightName, sampleRate_, &resampler);
    if (!shL || !shR) return false;

    decoders_[idx] = std::make_unique<obr::AmbisonicBinauralDecoder>(
        *shL, *shR, static_cast<size_t>(blockSize_), fftManager_.get());
    // shL and shR are immediately freed here (saves ~2-3 MiB of retained RAM!)
    return true;
}

void Obr3OAPool::buildEncodingMatrices() {
    obr::AudioBuffer inBuf(1, 1);
    obr::AudioBuffer outBuf(kNumSH, 1);
    inBuf[0][0] = 1.0f;

    auto fillRow = [&](float azDeg, float elDeg, float dst[kNumSH]) {
        obr::AmbisonicEncoder enc(1, 3);
        enc.SetSource(0, 1.0f, azDeg, elDeg, 1.0f);
        outBuf.Clear();
        enc.ProcessPlanarAudioData(inBuf, &outBuf);
        for (int q = 0; q < kNumSH; ++q) dst[q] = outBuf[static_cast<size_t>(q)][0];
    };

    // Virtual Stereo 2.0 (±30 deg)
    fillRow( 30.0f, 0.0f, stereoMat_[0]);
    fillRow(-30.0f, 0.0f, stereoMat_[1]);

    // Windows 5.1: FL(+30), FR(-30), C(0), LFE(0,-30), SL(+110), SR(-110)
    fillRow(  30.0f,   0.0f, sur51Mat_[0]);
    fillRow( -30.0f,   0.0f, sur51Mat_[1]);
    fillRow(   0.0f,   0.0f, sur51Mat_[2]);
    fillRow(   0.0f, -30.0f, sur51Mat_[3]);
    fillRow( 110.0f,   0.0f, sur51Mat_[4]);
    fillRow(-110.0f,   0.0f, sur51Mat_[5]);

    // Windows 7.1 order: FL(0), FR(1), C(2), LFE(3), RL(4)=+135, RR(5)=-135, SL(6)=+90, SR(7)=-90
    // (Automatically fixes Windows RL/RR-before-SL/SR vs IAMF SL/SR-before-RL/RR swap!)
    fillRow(  30.0f,   0.0f, sur71Mat_[0]);
    fillRow( -30.0f,   0.0f, sur71Mat_[1]);
    fillRow(   0.0f,   0.0f, sur71Mat_[2]);
    fillRow(   0.0f, -30.0f, sur71Mat_[3]);
    fillRow( 135.0f,   0.0f, sur71Mat_[4]);
    fillRow(-135.0f,   0.0f, sur71Mat_[5]);
    fillRow(  90.0f,   0.0f, sur71Mat_[6]);
    fillRow( -90.0f,   0.0f, sur71Mat_[7]);

    // Build max-rE 2D horizontal 3OA speaker decoding matrices (Home Theater 5.1 & 7.1).
    // Uses 2D max-rE order weights a_n = cos(n * pi / (2N + 2)) for N=3:
    //   n=0: 1.0000, n=1: 0.9239, n=2: 0.7071, n=3: 0.3827
    // with SN3D -> N2D dual-mode weighting & Voronoi angular sector weights (exact energy normalization!).
    constexpr float kMaxRe2D[4] = { 1.0f, 0.92387953f, 0.70710678f, 0.38268343f };
    // Horizontal 2D SN3D normalization: for order n >= 1, horizontal m = +/-n harmonics have
    // squared amplitude sum_m Y_{n,m}^2 = c_n where c_1=1, c_2=3/4, c_3=5/8.
    // Dual weight = (2 / c_n) for m=+/-n on horizontal ring; W gets 1.0.
    auto buildSpeakerDecoder = [&](const float* azDegs, const float* voronoiFrac,
                                   const int* winSlot, int numSpk, float dst[][kNumSH]) {
        std::memset(dst, 0, sizeof(float) * (numSpk == 5 ? 6 : 8) * kNumSH);
        constexpr float kDeg2Rad = 3.14159265358979323846f / 180.0f;
        for (int s = 0; s < numSpk; ++s) {
            const float az = azDegs[s] * kDeg2Rad;
            const float v = voronoiFrac[s];
            float* row = dst[winSlot[s]];
            // Evaluate 2D horizontal max-rE projection onto SN3D horizontal basis:
            //   ACN 0:  1
            //   ACN 1:  sin(az), ACN 3: cos(az)                       (c_1 = 1.0)
            //   ACN 4:  sqrt(3)/2 sin(2az), ACN 8: sqrt(3)/2 cos(2az) (c_2 = 0.75)
            //   ACN 9:  sqrt(5/8) sin(3az), ACN 15: sqrt(5/8) cos(3az)(c_3 = 0.625)
            row[0]  = v * kMaxRe2D[0];
            row[1]  = v * kMaxRe2D[1] * 2.0f * std::sin(az);
            row[3]  = v * kMaxRe2D[1] * 2.0f * std::cos(az);
            row[4]  = v * kMaxRe2D[2] * (2.0f / 0.8660254f) * std::sin(2.0f * az);
            row[8]  = v * kMaxRe2D[2] * (2.0f / 0.8660254f) * std::cos(2.0f * az);
            row[9]  = v * kMaxRe2D[3] * (2.0f / 0.7905694f) * std::sin(3.0f * az);
            row[15] = v * kMaxRe2D[3] * (2.0f / 0.7905694f) * std::cos(3.0f * az);
        }
        // Normalize total power for a frontal 0-deg unit plane wave to 1.0
        double p0 = 0.0;
        const int totCh = (numSpk == 5) ? 6 : 8;
        for (int c = 0; c < totCh; ++c) {
            if (c == 3) continue; // LFE
            double acc = 0.0;
            for (int q = 0; q < kNumSH; ++q) acc += double(dst[c][q]) * sur71Mat_[2][q];
            p0 += acc * acc;
        }
        const float norm = (p0 > 1e-9) ? static_cast<float>(1.0 / std::sqrt(p0)) : 1.0f;
        for (int c = 0; c < totCh; ++c) {
            for (int q = 0; q < kNumSH; ++q) dst[c][q] *= norm;
        }
    };

    // 5.1 horizontal speakers (exclude LFE slot 3): FL(+30), FR(-30), C(0), SL(+110), SR(-110)
    // Voronoi angular spans around 360 deg: C=30, FL=55, FR=55, SL=110, SR=110 (sum = 360)
    const float az51[5]  = {  30.0f, -30.0f,   0.0f, 110.0f, -110.0f };
    const float vor51[5] = { 55.f/360.f, 55.f/360.f, 30.f/360.f, 110.f/360.f, 110.f/360.f };
    const int   slot51[5]= { 0, 1, 2, 4, 5 };
    buildSpeakerDecoder(az51, vor51, slot51, 5, dec51Mat_);

    // 7.1 horizontal speakers (exclude LFE slot 3): FL(+30), FR(-30), C(0), RL(+135), RR(-135), SL(+90), SR(-90)
    // Voronoi spans: C=30, FL=45, FR=45, SL=52.5, SR=52.5, RL=67.5, RR=67.5 (sum = 360)
    const float az71[7]  = {  30.0f, -30.0f,   0.0f, 135.0f, -135.0f, 90.0f, -90.0f };
    const float vor71[7] = { 45.f/360.f, 45.f/360.f, 30.f/360.f, 67.5f/360.f, 67.5f/360.f, 52.5f/360.f, 52.5f/360.f };
    const int   slot71[7]= { 0, 1, 2, 4, 5, 6, 7 };
    buildSpeakerDecoder(az71, vor71, slot71, 7, dec71Mat_);
}

void Obr3OAPool::measureDirectPeakDelay() {
    auto* dec = decoders_[static_cast<int>(RoomProfile::Direct)].get();
    if (!dec) return;
    dec->ClearSignalState();
    shInBuf_.Clear();
    // Unit impulse at frontal 0 deg (ACN 0=1, 3=1, 6=-0.5, 8=sqrt(3)/2, 13=-sqrt(3/8), 15=sqrt(5/8))
    float sh0[kNumSH];
    std::memcpy(sh0, sur71Mat_[2], sizeof(sh0));
    for (int q = 0; q < kNumSH; ++q) shInBuf_[static_cast<size_t>(q)][0] = sh0[q];

    float bestPeak = 0.0f;
    int bestIdx = 104;
    for (int b = 0; b < 3; ++b) {
        if (b > 0) shInBuf_.Clear();
        dec->ProcessAudioBuffer(shInBuf_, &binOutBuf_);
        for (int i = 0; i < blockSize_; ++i) {
            const float v = std::abs(binOutBuf_[0][static_cast<size_t>(i)]);
            if (v > bestPeak) {
                bestPeak = v;
                bestIdx = b * blockSize_ + i;
            }
        }
    }
    measuredPeakDelay_ = bestIdx;
    dec->ClearSignalState();
}

void Obr3OAPool::clearProfileState(RoomProfile profile) noexcept {
    const int idx = static_cast<int>(profile);
    if (idx >= 0 && idx < 3 && decoders_[idx]) {
        decoders_[idx]->ClearSignalState();
    }
}

void Obr3OAPool::clearAllStates() noexcept {
    for (int i = 0; i < 3; ++i) {
        if (decoders_[i]) decoders_[i]->ClearSignalState();
    }
}

void Obr3OAPool::decode3OA(RoomProfile profile, const float* const* inSH16,
                           float* outL, float* outR, bool accumulate) noexcept {
    const int idx = static_cast<int>(profile);
    if (idx < 0 || idx >= 3 || !decoders_[idx]) return;

    const size_t n = static_cast<size_t>(blockSize_);
    for (int q = 0; q < kNumSH; ++q) {
        std::memcpy(shInBuf_[static_cast<size_t>(q)].begin(), inSH16[q], sizeof(float) * n);
    }

    decoders_[idx]->ProcessAudioBuffer(shInBuf_, &binOutBuf_);

    const float* srcL = binOutBuf_[0].begin();
    const float* srcR = binOutBuf_[1].begin();
    if (accumulate) {
        for (size_t i = 0; i < n; ++i) {
            outL[i] += srcL[i];
            outR[i] += srcR[i];
        }
    } else {
        std::memcpy(outL, srcL, sizeof(float) * n);
        std::memcpy(outR, srcR, sizeof(float) * n);
    }
}

void Obr3OAPool::encodeStereoTo3OA(const float* inL, const float* inR,
                                   float* const* outSH16, int numSamples,
                                   bool accumulate) const noexcept {
    for (int q = 0; q < kNumSH; ++q) {
        const float wL = stereoMat_[0][q];
        const float wR = stereoMat_[1][q];
        float* dst = outSH16[q];
        if (accumulate) {
            for (int i = 0; i < numSamples; ++i) dst[i] += inL[i] * wL + inR[i] * wR;
        } else {
            for (int i = 0; i < numSamples; ++i) dst[i] = inL[i] * wL + inR[i] * wR;
        }
    }
}

void Obr3OAPool::encodeWindowsSurroundTo3OA(const float* const* winCh, int numCh,
                                            bool is51Layout, float* const* outSH16,
                                            int numSamples) const noexcept {
    for (int q = 0; q < kNumSH; ++q) {
        std::memset(outSH16[q], 0, sizeof(float) * static_cast<size_t>(numSamples));
    }
    const int nUse = is51Layout ? std::min(numCh, 6) : std::min(numCh, 8);
    for (int c = 0; c < nUse; ++c) {
        if (!winCh[c]) continue;
        const float* src = winCh[c];
        const float* row = is51Layout ? sur51Mat_[c] : sur71Mat_[c];
        for (int q = 0; q < kNumSH; ++q) {
            const float w = row[q];
            if (std::abs(w) < 1e-7f) continue;
            float* dst = outSH16[q];
            for (int i = 0; i < numSamples; ++i) {
                dst[i] += src[i] * w;
            }
        }
    }
}

void Obr3OAPool::injectMonoSubToW(const float* lpL, const float* lpR,
                                  float* shW, int numSamples) noexcept {
    // Matches mono direct center energy D = (L + R) / sqrt(2) -> W = D * 1.0
    constexpr float kInvSqrt2 = 0.7071067811865475f;
    for (int i = 0; i < numSamples; ++i) {
        shW[i] += (lpL[i] + lpR[i]) * kInvSqrt2;
    }
}

void Obr3OAPool::decode3OAToSpeakers(const float* const* inSH16,
                                     const float* subL, const float* subR,
                                     float* const* outWinCh, int numOutCh,
                                     int numSamples, bool lfeMinus10Db) const noexcept {
    const bool is71 = (numOutCh >= 8);
    const int nCh = is71 ? 8 : std::min(numOutCh, 6);
    const float (*mat)[kNumSH] = is71 ? dec71Mat_ : dec51Mat_;

    for (int c = 0; c < numOutCh; ++c) {
        std::memset(outWinCh[c], 0, sizeof(float) * static_cast<size_t>(numSamples));
    }

    // Horizontal 3OA non-zero indices: 0, 1, 3, 4, 8, 9, 15
    static constexpr int kHorizIdx[7] = { 0, 1, 3, 4, 8, 9, 15 };
    for (int c = 0; c < nCh; ++c) {
        if (c == 3) continue; // LFE handled below
        float* dst = outWinCh[c];
        for (int h = 0; h < 7; ++h) {
            const int q = kHorizIdx[h];
            const float w = mat[c][q];
            if (std::abs(w) < 1e-7f) continue;
            const float* src = inSH16[q];
            for (int i = 0; i < numSamples; ++i) dst[i] += src[i] * w;
        }
    }

    // LFE channel (slot 3): clean mono sum of LR4 low-pass sub-bass
    if (nCh >= 4 && subL && subR) {
        // Optional -10 dB AVR calibration (0.316228) vs 0 dB PC speaker (0.50 -> -6 dB sum)
        const float lfeGain = lfeMinus10Db ? (0.5f * 0.31622777f) : 0.5f;
        float* lfe = outWinCh[3];
        for (int i = 0; i < numSamples; ++i) {
            lfe[i] = (subL[i] + subR[i]) * lfeGain;
        }
    }
}

}  // namespace spatial
