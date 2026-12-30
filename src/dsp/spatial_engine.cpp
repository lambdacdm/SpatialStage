#include "dsp/spatial_engine.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
#include <pmmintrin.h>
#include <xmmintrin.h>
#endif

namespace spatial {

void SpatialEngine::enableAudioThreadFtzDaz() noexcept {
#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
#endif
}

bool SpatialEngine::prepare(int sampleRate) {
    sampleRate_ = sampleRate;
    if (!obrPool_.prepare(sampleRate, kBlockSize)) {
        return false;
    }

    upmixers_[0].prepare(sampleRate, LatencyMode::VideoLowLatency, kBlockSize);
    upmixers_[1].prepare(sampleRate, LatencyMode::MusicBalanced,   kBlockSize);
    upmixers_[2].prepare(sampleRate, LatencyMode::MusicHighRes,    kBlockSize);
    upmixers_[0].setRoomCalibrations(obrPool_);
    upmixers_[1].setRoomCalibrations(obrPool_);
    upmixers_[2].setRoomCalibrations(obrPool_);

    lr4_.prepare(sampleRate, 80.0f, 16384);
    eq_.prepare(sampleRate);
    hpCalEq_[0].prepare(sampleRate);
    hpCalEq_[1].prepare(sampleRate);
    flavorEq_[0].prepare(sampleRate);
    flavorEq_[1].prepare(sampleRate);
    personalHearing_.prepare(sampleRate);
    hearingTestGen_.prepare(sampleRate);
    // Lock Discrete71Convolver BS.1770 reference energy to OBR KU100 frontal/diffuse calibration!
    const float refGain = obrPool_.roomCal(RoomProfile::Ambient).frontalVocalGain;
    const float refEnergy = std::clamp(refGain * refGain, 0.10f, 1.5f);
    discreteConvolver_.prepare(sampleRate, refEnergy);

    // Measure OBR 3OA BS.1770 diffuse-field reference energies for {Ambient, Direct, Reverberant}
    // via unit-impulse probing (touches 0 lines of obr_pool.* -> 0.000e+00 OBR parity guaranteed!).
    float ref3OAEnergy[3] = { 0.36f, 0.36f, 0.36f };
    {
        std::array<float, kBlockSize> impBlk{}, zeroBlk{}, oL{}, oR{};
        impBlk[0] = 1.0f;
        const float* inPtrs[16] = {};
        const int blocksRoom = std::clamp(static_cast<int>(std::ceil(0.180 * sampleRate / kBlockSize)), 4, 160);
        for (int r = 0; r < 3; ++r) {
            const auto rp = static_cast<RoomProfile>(r);
            const int nBlks = (rp == RoomProfile::Direct) ? 3 : blocksRoom;
            std::array<std::vector<float>, 16> shL{}, shR{};
            for (int q = 0; q < 16; ++q) {
                shL[static_cast<size_t>(q)].assign(static_cast<size_t>(nBlks * kBlockSize), 0.0f);
                shR[static_cast<size_t>(q)].assign(static_cast<size_t>(nBlks * kBlockSize), 0.0f);
                obrPool_.clearProfileState(rp);
                for (int b = 0; b < nBlks; ++b) {
                    for (int c = 0; c < 16; ++c) inPtrs[c] = (b == 0 && c == q) ? impBlk.data() : zeroBlk.data();
                    obrPool_.decode3OA(rp, inPtrs, oL.data(), oR.data(), false);
                    std::memcpy(shL[static_cast<size_t>(q)].data() + static_cast<size_t>(b) * kBlockSize,
                                oL.data(), sizeof(float) * kBlockSize);
                    std::memcpy(shR[static_cast<size_t>(q)].data() + static_cast<size_t>(b) * kBlockSize,
                                oR.data(), sizeof(float) * kBlockSize);
                }
            }
            ref3OAEnergy[r] = static_cast<float>(CustomSofa3OADecoder::measure3OABs1770DiffuseEnergy(shL, shR, sampleRate));
        }
        obrPool_.clearAllStates();
    }
    customSofa3OA_.prepare(sampleRate, ref3OAEnergy);
    adjustableRoom_.prepare(sampleRate, obrPool_, ref3OAEnergy[static_cast<int>(RoomProfile::Ambient)]);

    radarAudition_.prepare(sampleRate);
    leveler_.prepare(sampleRate);
    limiter_.prepare(sampleRate, 8, -1.0f, 2.0f);
    lfeLpf_.prepare(static_cast<double>(sampleRate), 120.0);
    lfeDelayRing_.assign(kLfeDelayMax, 0.0f);
    // 2nd-order Butterworth 120 Hz passband group delay at fc/2 (60 Hz) = 2.207 ms across all sample rates
    lfeLpfGdSamples_ = static_cast<int>(std::lround(0.002207 * static_cast<double>(sampleRate)));
    paramSmoothAlpha_ = 1.0f - std::exp(-1.0f / static_cast<float>(std::max(1.0, static_cast<double>(sampleRate) * 0.010)));
    WideStage3OAUpmixer::computeHorizontalSH3(0.0f, nativeCenterSH_);
    workshop_.prepare(sampleRate, obrPool_);

#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
    earyRef_.prepare(sampleRate, (sampleRate > 64000) ? 2048 : 1024, kBlockSize);
#endif

    dryRingL_.assign(kDryDelayMax, 0.0f);
    dryRingR_.assign(kDryDelayMax, 0.0f);
    dryRingWrite_ = 0;
    for (int c = 0; c < kMaxCh; ++c) {
        htDryRing_[c].assign(kHtDryDelayMax, 0.0f);
    }
    htDryRingWrite_ = 0;

    for (int c = 0; c < kMaxCh; ++c) {
        workInPtrs_[c] = workIn_[c].data();
        hpCalWorkPtrs_[c] = hpCalWork_[c].data();
        hpCalAltPtrs_[c] = hpCalAlt_[c].data();
    }
    for (int q = 0; q < 16; ++q) {
        shAmbPtrs_[q] = shAmb_[q].data();
        shDirPtrs_[q] = shDir_[q].data();
    }
    for (int c = 0; c < 8; ++c) earyWin8Ptrs_[c] = earyWin8_[c].data();

    transitionFadeTotal_ = std::max(64, sampleRate / 100); // 10 ms
    reset();
    publishedAlgoLatencySamples_.store(computePublishedAlgoLatency(lastPublishedParams_), std::memory_order_release);
    return true;
}

void SpatialEngine::reset() noexcept {
    obrPool_.clearAllStates();
    for (auto& u : upmixers_) u.reset();
    lr4_.reset();
    eq_.reset();
    hpCalEq_[0].reset();
    hpCalEq_[1].reset();
    hpCalActiveBank_ = 0;
    hpCalWetMix_ = 0.0f;
    hpCalSwapFade_ = 0;
    lastHpCalEffectiveOn_ = false;
    flavorEq_[0].reset();
    flavorEq_[1].reset();
    flavorActiveBank_ = 0;
    flavorWetMix_ = 0.0f;
    flavorSwapFade_ = 0;
    lastFlavorEffectiveOn_ = false;
    personalHearing_.reset();
    hearingTestGen_.reset();
    discreteConvolver_.resetRtState();
    if (customSofa3OA_.hasReadySlotRt()) {
        customSofa3OA_.resetRtState();
    }
    adjustableRoom_.resetRtState();
    radarAudition_.reset();
    lastUseDiscretePinna_ = false;
    lastUseCustom3OA_ = false;
    lastUseAdjustableRoom_ = false;
    leveler_.reset();
    limiter_.reset();
    lfeLpf_.reset();
    std::fill(lfeDelayRing_.begin(), lfeDelayRing_.end(), 0.0f);
    lfeDelayWrite_ = 0;
    workshop_.resetDspStateOnly();
#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
    earyRef_.reset();
#endif
    std::fill(dryRingL_.begin(), dryRingL_.end(), 0.0f);
    std::fill(dryRingR_.begin(), dryRingR_.end(), 0.0f);
    dryRingWrite_ = 0;
    for (int c = 0; c < kMaxCh; ++c) {
        std::fill(htDryRing_[c].begin(), htDryRing_[c].end(), 0.0f);
    }
    htDryRingWrite_ = 0;
    detectedNativeSurround_ = false;
    detectedIs51_ = false;
    lastEngineMode_ = EngineMode::WideStage3OA;
    lastRoomProfile_ = RoomProfile::Ambient;
    lastLatencyMode_ = LatencyMode::MusicBalanced;
    lastOutputTarget_ = OutputTarget::Headphones;
    lastNativeSurround_ = false;
    lastDetectedIs51_ = false;
    lastNativeLfeDryBypass_ = true;
    seen71SideCh_ = false;
    surroundActiveBlocks_ = 0;
    surroundSilentBlocks_ = 0;
    spatialWetMix_ = 1.0f;
    spatialState_ = SpatialBypassState::Active;
    spatialStateInited_ = false;
    spatialWarmupRem_ = 0;
    assumedWorkshopStft_ = 0;
    workshopWakeupPendingReconcile_ = false;
    nativeGainsInited_ = true;
    transitionFadeSamples_ = 0;
    directDrainBlocks_ = 0;
    nativeDirectDrainBlocks_ = 0;
    dirtyObrMask_ = 0;
    dirtyUpmixerMask_ = 0;
    dirtyAdjustableRoom_ = false;
    dirtyCustom3OA_ = false;
    dirtyDiscrete_ = false;
    dirtyWorkshop_ = false;
    dirtyLr4_ = false;
    dirtyLfe_ = false;
    dirtyEary_ = false;
    dirtyDryRing_ = false;
    dirtyHtDryRing_ = false;
    lastRtWorkshopEpoch_ = workshopCompileEpoch_.load(std::memory_order_acquire);
    rtLatencyValid_.store(false, std::memory_order_release);
    rtAlgoLatencySamples_.store(limiter_.latencySamples(), std::memory_order_relaxed);
    publishedAlgoLatencySamples_.store(computePublishedAlgoLatency(lastPublishedParams_), std::memory_order_release);
    lastWorkshopActive_ = false;
    lastWorkshopRoom_ = RoomProfile::Ambient;
    smoothLfeGain_ = 1.0f;
    smoothSurroundGain_ = 1.0f;
    smoothNativeVocalBoost_ = 1.0f;
    unifiedPreampDb_ = 0.0f;
    unifiedPreampStartDb_ = 0.0f;
    unifiedPreampTargetDb_ = 0.0f;
    unifiedPreampGain_ = 1.0f;
    unifiedPreampRampRem_ = 0;
    unifiedPreampHash_ = 0;
    unifiedPreampHashValid_ = false;
    cachedUnifiedAutoDb_ = 0.0f;
    cachedUnifiedTotalDb_ = 0.0f;
    bassGainInited_ = false;
    inRmsAcc_ = 0.0f;
    outRmsAcc_ = 0.0f;
}

void SpatialEngine::setModeCalibrationDb(EngineMode mode, RoomProfile room, float gainDb) noexcept {
    const int m = static_cast<int>(mode);
    const int r = static_cast<int>(room);
    if (m >= 0 && m < 4 && r >= 0 && r < 3) {
        modeTrimDb_[m][r] = gainDb;
    }
}

float SpatialEngine::getModeCalibrationDb(EngineMode mode, RoomProfile room) const noexcept {
    const int m = static_cast<int>(mode);
    const int r = static_cast<int>(room);
    if (m >= 0 && m < 4 && r >= 0 && r < 3) return modeTrimDb_[m][r];
    return 0.0f;
}

PinnaWavLoadResult SpatialEngine::loadCustomPinnaFromPath(const std::wstring& widePath) {
    PinnaWavLoadResult res{};
    std::error_code ec;
    const std::filesystem::path p(widePath);
    if (!std::filesystem::exists(p, ec) || ec || !std::filesystem::is_regular_file(p, ec) || ec) {
        res.errorMsg = "文件不存在或无法访问";
        return res;
    }

    std::wstring ext = p.extension().wstring();
    for (auto& c : ext) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');

    const auto fsz = std::filesystem::file_size(p, ec);
    constexpr uint64_t kMaxWav = 16ULL * 1024ULL * 1024ULL;
    constexpr uint64_t kMaxSofa = 64ULL * 1024ULL * 1024ULL;
    if (ec || fsz < 44u || fsz > kMaxSofa) {
        res.errorMsg = (ext == L".wav") ? "WAV 文件大小超出限制（最大支持 16 MB）"
                                        : "耳模文件大小超出限制（最大支持 64 MB）";
        return res;
    }
    if (ext == L".wav" && fsz > kMaxWav) {
        res.errorMsg = "WAV 文件大小超出限制（最大支持 16 MB）";
        return res;
    }

    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) {
        res.errorMsg = "无法打开耳模文件";
        return res;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(fsz));
    if (!ifs.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(fsz))) {
        res.errorMsg = "读取耳模文件失败";
        return res;
    }
    const std::u8string u8 = p.filename().u8string();
    std::string label(reinterpret_cast<const char*>(u8.data()), u8.size());
    return loadCustomPinnaFromMemory(bytes.data(), bytes.size(), label);
}

PinnaWavLoadResult SpatialEngine::loadCustomPinnaFromMemory(const uint8_t* bytes, size_t size,
                                                            const std::string& label) {
    PinnaWavLoadResult res{};
    if (!bytes || size < 44u) {
        res.errorMsg = "无效的耳模文件数据";
        return res;
    }
    const bool isHdf5 = (size >= 64u && std::memcmp(bytes, "\211HDF\r\n\032\n", 8) == 0);
    const bool isRiff = (std::memcmp(bytes, "RIFF", 4) == 0);
    if (isHdf5) {
        // Single-pass HDF5 decompression shared across Discrete71Convolver (Phase 1) & CustomSofa3OADecoder (Phase 2)
        ParsedSofaData parsed = parseSofaFromMemory(bytes, size);
        if (!parsed.ok) {
            res.errorMsg = parsed.errorMsg;
            return res;
        }
        res = discreteConvolver_.loadCustomSofaFromParsed(parsed, label);
        if (!res.ok) return res;

        if (res.isDryHrir) {
            const auto c3 = customSofa3OA_.compileFromParsedSofa(parsed, /*isDryHrir=*/true);
            res.supports3OA = c3.ok && c3.supports3OA;
            res.sphereCoveragePct = c3.sphereCoveragePct;
        } else {
            customSofa3OA_.clear();
            res.supports3OA = false;
        }
        return res;
    }
    if (isRiff) {
        if (size > 16u * 1024u * 1024u) {
            res.errorMsg = "WAV 文件大小超出限制（最大支持 16 MB）";
            return res;
        }
        res = discreteConvolver_.loadCustomWavFromMemory(bytes, size, label);
        if (res.ok) {
            customSofa3OA_.clear();
            res.supports3OA = false;
        }
        return res;
    }
    res.errorMsg = "仅支持 .wav（14ch/7ch）或标准 HRIR .sofa 耳模文件";
    return res;
}

void SpatialEngine::clearCustomPinna() {
    discreteConvolver_.clearCustomWav();
    customSofa3OA_.clear();
}

int SpatialEngine::computePublishedAlgoLatency(const SpatialParams& p) const noexcept {
    const int limDelay = limiter_.latencySamples();
    if (p.bypassAllEffects || !p.spatialEnabled) return limDelay;

    const bool isHp = (p.outputTarget == OutputTarget::Headphones);
    const bool assumedNative = (p.inputOverride == InputOverride::ForceNativeSurround);
    const bool useC3 = isHp &&
                       (p.pinnaProfileId == static_cast<int>(PinnaProfileId::CustomWav)) &&
                       customSofa3OA_.hasReadySlotRt() &&
                       (p.workshopEnabled ||
                        (!assumedNative && p.engineMode == EngineMode::WideStage3OA));
    const bool useDisc = isHp && !p.workshopEnabled && !useC3 && (p.pinnaProfileId != 0);
    const int obrPeak = isHp
        ? (useC3 ? customSofa3OA_.activeMetricsRt().peakDelaySamples
                 : (useDisc ? discreteConvolver_.activeMetricsRt().peakDelaySamples : obrPool_.measuredDirectPeakDelay()))
        : 0;
    if (p.workshopEnabled) {
        return workshop_.currentLatencySamples(assumedNative) + obrPeak + limDelay;
    }
    if (assumedNative) return obrPeak + limDelay;

    switch (p.engineMode) {
        case EngineMode::VirtualStereo20:
            return obrPeak + limDelay;
        case EngineMode::EaryRef:
#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
            return earyRef_.latencySamples() + obrPeak + limDelay;
#else
            return obrPeak + limDelay;
#endif
        case EngineMode::WideStage3OA:
        case EngineMode::WideStage71OBR:
        default: {
            const int lm = std::clamp(static_cast<int>(p.latencyMode), 0, 2);
            return upmixers_[lm].latencySamples() + obrPeak + limDelay;
        }
    }
}

int SpatialEngine::currentAlgoLatencySamples() const noexcept {
    if (rtLatencyValid_.load(std::memory_order_acquire)) {
        return rtAlgoLatencySamples_.load(std::memory_order_acquire);
    }
    return publishedAlgoLatencySamples_.load(std::memory_order_acquire);
}

int SpatialEngine::computeWakeupWarmupSamples(const SpatialParams& p,
                                              bool homeTheaterOut,
                                              bool workshopActive,
                                              bool useAdjustableRoom,
                                              int upmixLatency,
                                              int obrPeak,
                                              int activeLfDelay,
                                              bool workshopScriptChanged) const noexcept {
    // Pure 0-delay Home Theater native 5.1/7.1 passthrough never needs warmup.
    if (homeTheaterOut && !workshopActive && detectedNativeSurround_) {
        return 0;
    }
    int warm = upmixLatency + obrPeak;

    // 1. WOLA step-cliff + 3 ms gain-EMA margin for STFT upmixers
    if (!workshopActive && upmixLatency > 0) {
        const int wolaMargin = std::min(upmixLatency / 2, std::max(64, sampleRate_ / 100));
        warm = std::max(warm, upmixLatency + obrPeak + wolaMargin);
    }

    // 2. LR4 4th-order Butterworth sub-bass group delay margin (tau_peak ~= 0.55 * fs / fc)
    const bool usesLr4Bass =
        (workshopActive && !detectedNativeSurround_) ||
        (!homeTheaterOut && !detectedNativeSurround_ &&
         (p.engineMode == EngineMode::WideStage3OA || p.engineMode == EngineMode::WideStage71OBR) &&
         p.bassBypassEnabled) ||
        (homeTheaterOut && !workshopActive && !detectedNativeSurround_ && p.bassBypassEnabled);
    if (usesLr4Bass) {
        const float fc = std::clamp(workshopActive ? 80.0f : p.bassBypassHz, 40.0f, 300.0f);
        const int lr4Gd = static_cast<int>(std::ceil(0.55 * static_cast<double>(sampleRate_) / static_cast<double>(fc)));
        const int bassDelay = upmixLatency + (homeTheaterOut ? 0 : activeLfDelay) + lr4Gd;
        warm = std::max(warm, bassDelay);
    }

    // 3. Native 5.1/7.1 dry LFE 120 Hz LPF + alignment ring warmup margin
    if (detectedNativeSurround_ && !homeTheaterOut && !workshopActive && p.nativeLfeDryBypass) {
        const int lfeComp = std::max(0, activeLfDelay - lfeLpfGdSamples_);
        warm = std::max(warm, lfeComp + 2 * lfeLpfGdSamples_);
    }

    // 4. Workshop 1-block voice spawn ramp (+ 15 ms empty-bank xfade if script changed while asleep)
    if (workshopActive) {
        int wsWarm = std::max(upmixLatency + obrPeak, kBlockSize + obrPeak);
        if (upmixLatency > 0) {
            wsWarm = std::max(wsWarm, upmixLatency + obrPeak + std::max(64, sampleRate_ / 100));
        }
        if (workshopScriptChanged) {
            wsWarm += static_cast<int>(std::lround(0.015 * static_cast<double>(sampleRate_)));
        }
        warm = std::max(warm, wsWarm);
    }

    // 5. Headphones Direct HRIR & Room Early-Reflection floor (eliminates cold-room loudness dip)
    if (!homeTheaterOut) {
        const bool longRoom = (p.roomProfile == RoomProfile::Reverberant) || useAdjustableRoom;
        const int roomFloor = longRoom
            ? static_cast<int>(std::ceil(0.020 * static_cast<double>(sampleRate_)))  // 20 ms ER fill
            : static_cast<int>(std::ceil(0.006 * static_cast<double>(sampleRate_))); // 6 ms HRIR floor
        warm = std::max(warm, upmixLatency + std::max(obrPeak, roomFloor));
    }
    return std::max(0, warm);
}

void SpatialEngine::clearDirtySpatializersRt() noexcept {
    if (dirtyObrMask_ != 0) {
        for (int r = 0; r < 3; ++r) {
            if (dirtyObrMask_ & (1u << r)) {
                obrPool_.clearProfileState(static_cast<RoomProfile>(r));
            }
        }
        dirtyObrMask_ = 0;
    }
    if (dirtyAdjustableRoom_) {
        adjustableRoom_.resetRtState();
        dirtyAdjustableRoom_ = false;
    }
    if (dirtyCustom3OA_) {
        if (customSofa3OA_.hasReadySlotRt()) {
            customSofa3OA_.resetRtState();
        }
        dirtyCustom3OA_ = false;
    }
    if (dirtyDiscrete_) {
        discreteConvolver_.resetRtState();
        dirtyDiscrete_ = false;
    }
    if (dirtyUpmixerMask_ != 0) {
        for (int lm = 0; lm < 3; ++lm) {
            if (dirtyUpmixerMask_ & (1u << lm)) {
                upmixers_[lm].reset();
            }
        }
        dirtyUpmixerMask_ = 0;
    }
    if (dirtyLr4_) {
        lr4_.reset();
        dirtyLr4_ = false;
    }
    if (dirtyWorkshop_) {
        workshop_.resetDspStateOnly(detectedNativeSurround_);
        dirtyWorkshop_ = false;
    }
#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
    if (dirtyEary_) {
        earyRef_.reset();
        dirtyEary_ = false;
    }
#endif
    if (dirtyLfe_) {
        lfeLpf_.reset();
        std::fill(lfeDelayRing_.begin(), lfeDelayRing_.end(), 0.0f);
        lfeDelayWrite_ = 0;
        dirtyLfe_ = false;
    }
    if (dirtyDryRing_) {
        std::fill(dryRingL_.begin(), dryRingL_.end(), 0.0f);
        std::fill(dryRingR_.begin(), dryRingR_.end(), 0.0f);
        dryRingWrite_ = 0;
        dirtyDryRing_ = false;
    }
    if (dirtyHtDryRing_) {
        for (int c = 0; c < kMaxCh; ++c) {
            std::fill(htDryRing_[c].begin(), htDryRing_[c].end(), 0.0f);
        }
        htDryRingWrite_ = 0;
        dirtyHtDryRing_ = false;
    }
    directDrainBlocks_ = 0;
    nativeDirectDrainBlocks_ = 0;
    bassGainInited_ = false;
    nativeGainsInited_ = false;
    lastUseAdjustableRoom_ = false;
}

void SpatialEngine::resetPostChainForTargetSwitch() noexcept {
    hpCalEq_[0].reset();
    hpCalEq_[1].reset();
    hpCalWetMix_ = 0.0f;
    hpCalSwapFade_ = 0;
    lastHpCalEffectiveOn_ = false;
    flavorEq_[0].reset();
    flavorEq_[1].reset();
    flavorWetMix_ = 0.0f;
    flavorSwapFade_ = 0;
    lastFlavorEffectiveOn_ = false;
    unifiedPreampDb_ = 0.0f;
    unifiedPreampStartDb_ = 0.0f;
    unifiedPreampTargetDb_ = 0.0f;
    unifiedPreampGain_ = 1.0f;
    unifiedPreampRampRem_ = 0;
    unifiedPreampHashValid_ = false;
    personalHearing_.reset();
    hearingTestGen_.stopImmediate();
    limiter_.reset();
}

void SpatialEngine::downmixSurroundBS775(const float* const* ch, int numCh,
                                         float* outL, float* outR, int numSamples) noexcept {
    // Branchless ITU-R BS.775 5.1/7.1 -> 2.0 downmix (unused ch 6/7 are zeroed for 6ch inputs):
    //   L = FL + 0.7071*C + 0.7071*ch4 + 0.7071*ch6 + 0.5*LFE
    //   R = FR + 0.7071*C + 0.7071*ch5 + 0.7071*ch7 + 0.5*LFE
    constexpr float kInvSqrt2 = 0.7071067811865475f;
    constexpr float kLfeMix   = 0.5f;
    const float* fl  = ch[0];
    const float* fr  = ch[1];
    const float* c   = (numCh > 2) ? ch[2] : nullptr;
    const float* lfe = (numCh > 3) ? ch[3] : nullptr;
    const float* rl  = (numCh > 4) ? ch[4] : nullptr;
    const float* rr  = (numCh > 5) ? ch[5] : nullptr;
    const float* sl  = (numCh > 6) ? ch[6] : nullptr;
    const float* sr  = (numCh > 7) ? ch[7] : nullptr;
    for (int i = 0; i < numSamples; ++i) {
        const float cTerm   = c   ? (c[i]   * kInvSqrt2) : 0.0f;
        const float lfeTerm = lfe ? (lfe[i] * kLfeMix)   : 0.0f;
        const float surL    = (rl ? rl[i] : 0.0f) + (sl ? sl[i] : 0.0f);
        const float surR    = (rr ? rr[i] : 0.0f) + (sr ? sr[i] : 0.0f);
        outL[i] = fl[i] + cTerm + surL * kInvSqrt2 + lfeTerm;
        outR[i] = fr[i] + cTerm + surR * kInvSqrt2 + lfeTerm;
    }
}

void SpatialEngine::updateInputDetector(const float* const* inCh, int numInCh, const SpatialParams& p) noexcept {
    if (numInCh < 6 || p.inputOverride == InputOverride::ForceStereoUpmix) {
        detectedNativeSurround_ = false;
        detectedIs51_ = false;
        seen71SideCh_ = false;
        surroundActiveBlocks_ = 0;
        surroundSilentBlocks_ = 0;
        return;
    }
    if (p.inputOverride == InputOverride::ForceNativeSurround) {
        detectedNativeSurround_ = true;
        detectedIs51_ = (numInCh == 6);
        if (numInCh >= 8) seen71SideCh_ = true;
        return;
    }

    // Measure RMS across channels 2..numInCh-1 (C, LFE, RL, RR, SL, SR)
    double sumSur = 0.0;
    double sumRLRR = 0.0, sumSLSR = 0.0;
    const int nUse = std::min(numInCh, 8);
    for (int c = 2; c < nUse; ++c) {
        double chE = 0.0;
        const float* s = inCh[c];
        for (int i = 0; i < kBlockSize; ++i) chE += static_cast<double>(s[i]) * s[i];
        sumSur += chE;
        if (c == 4 || c == 5) sumRLRR += chE;
        if (c == 6 || c == 7) sumSLSR += chE;
    }
    const double meanSq = sumSur / static_cast<double>((nUse - 2) * kBlockSize);
    // -65 dBFS RMS threshold (~3.16e-7 power) prevents 16-bit dither false triggers
    constexpr double kActivePowerThresh = 3.16e-7;
    const int blocksFor150ms = std::max(2, static_cast<int>(std::round(0.150 * sampleRate_ / kBlockSize)));
    const int blocksFor20s   = std::max(100, static_cast<int>(std::round(20.0 * sampleRate_ / kBlockSize)));

    if (meanSq > kActivePowerThresh) {
        surroundSilentBlocks_ = 0;
        if (numInCh >= 8 && sumSLSR > kActivePowerThresh * kBlockSize) {
            seen71SideCh_ = true;
        }
        if (++surroundActiveBlocks_ >= blocksFor150ms) {
            detectedNativeSurround_ = true;
            // Sticky 7.1 side-channel latch: once ch 6/7 (SL/SR) have carried signal, never flap to 5.1 on brief silence!
            detectedIs51_ = (numInCh == 6) ||
                            (!seen71SideCh_ && sumRLRR > kActivePowerThresh * kBlockSize &&
                             sumSLSR < kActivePowerThresh * 0.01 * kBlockSize);
        }
    } else {
        surroundActiveBlocks_ = 0;
        if (detectedNativeSurround_) {
            if (++surroundSilentBlocks_ >= blocksFor20s) {
                detectedNativeSurround_ = false;
                detectedIs51_ = false;
                seen71SideCh_ = false;
                surroundSilentBlocks_ = 0;
            }
        }
    }
}

void SpatialEngine::writeDryDelay(const float* inL, const float* inR,
                                  float* delL, float* delR, int delaySamples) noexcept {
    const int d = std::clamp(delaySamples, 0, kDryDelayMax - 1);
    int w = dryRingWrite_;
    for (int i = 0; i < kBlockSize; ++i) {
        dryRingL_[static_cast<size_t>(w)] = inL[i];
        dryRingR_[static_cast<size_t>(w)] = inR[i];
        int r = w - d;
        if (r < 0) r += kDryDelayMax;
        delL[i] = dryRingL_[static_cast<size_t>(r)];
        delR[i] = dryRingR_[static_cast<size_t>(r)];
        if (++w >= kDryDelayMax) w = 0;
    }
    dryRingWrite_ = w;
}

void SpatialEngine::writeHtDryDelay(int numCh, int delaySamples) noexcept {
    const int d = std::clamp(delaySamples, 0, kHtDryDelayMax - 1);
    const int nC = std::clamp(numCh, 1, kMaxCh);
    int w = htDryRingWrite_;
    for (int i = 0; i < kBlockSize; ++i) {
        int r = w - d;
        if (r < 0) r += kHtDryDelayMax;
        for (int c = 0; c < nC; ++c) {
            htDryRing_[c][static_cast<size_t>(w)] = workIn_[c][i];
            htDelayedDry_[c][i] = htDryRing_[c][static_cast<size_t>(r)];
        }
        if (++w >= kHtDryDelayMax) w = 0;
    }
    htDryRingWrite_ = w;
}

void SpatialEngine::applyUnifiedEq(float* const* chBufs, int numCh,
                                   const SpatialParams& p, bool homeTheaterOut,
                                   bool spatialActiveForHpCal) noexcept {
    // Dedicated Unified Parametric EQ / Headphone Hardware Calibration EQ (dual-bank 10 ms clickless crossfade!)
    //   - Bit-exact 0.000e+00 zero-cost bypass when OFF and hpCalWetMix_ == 0
    //   - Zero transient overshoot on cold OFF -> ON (snapPreamp=true on incoming bank)
    //   - Overlapping hpCalProfileEpoch guard: waits <= 10 ms if a swap fade is already in progress (zero pop!)
    //   - Home Theater bypass & hpCalOnlyWhenSpatialOn ONLY apply when headphone-bound (`hpCalBypassInHomeTheater == true`),
    //     so pure manual Pro-Q EQ works cleanly across 5.1/7.1 speakers AND stereo bypass without deadlocking!
    const int eqCh = std::clamp(numCh, 1, kMaxCh);
    const float hpUserPre = std::isfinite(p.hpCalUserPreampDb) ? p.hpCalUserPreampDb : 0.0f;
    const bool bypassForHt = homeTheaterOut && p.hpCalBypassInHomeTheater;
    const bool pausedForSpatial = p.hpCalBypassInHomeTheater && p.hpCalOnlyWhenSpatialOn && !spatialActiveForHpCal;
    const bool effectiveHpCalOn = !p.eqMasterBypass && p.hpCalEqEnabled &&
                                  (p.hpCalPeqCount > 0 || std::abs(hpUserPre) > 0.01f) &&
                                  !bypassForHt && !pausedForSpatial;

    if (!effectiveHpCalOn && hpCalWetMix_ <= 0.0f) {
        if (lastHpCalEffectiveOn_ || hpCalSwapFade_ > 0) {
            hpCalEq_[0].reset();
            hpCalEq_[1].reset();
            hpCalSwapFade_ = 0;
            lastHpCalEffectiveOn_ = false;
        }
        lastHpCalProfileEpoch_ = p.hpCalProfileEpoch;
        return;
    }

    // Pure LTI filtering ONLY (0.0 dB external preamp) — single unified post-EQ preamp runs in applyUnifiedPostEqPreamp!
    if (effectiveHpCalOn && !lastHpCalEffectiveOn_) {
        const bool coldStart = (hpCalWetMix_ <= 1e-5f);
        if (coldStart) {
            hpCalEq_[hpCalActiveBank_].reset();
        }
        hpCalEq_[hpCalActiveBank_].updateFromHpCalParams(p, true, /*snapPreamp=*/coldStart, true, 0.0f);
        hpCalSwapFade_ = 0;
        lastHpCalProfileEpoch_ = p.hpCalProfileEpoch;
    } else if (effectiveHpCalOn && hpCalSwapFade_ == 0 && p.hpCalProfileEpoch != lastHpCalProfileEpoch_) {
        // Discrete topology/headphone/target switch -> prepare alternate bank & 10 ms clickless crossfade!
        // (If a fade is already running, hold epoch until it completes monotonically -> zero mid-fade jump!)
        const int nextBank = 1 - hpCalActiveBank_;
        hpCalEq_[nextBank].reset();
        hpCalEq_[nextBank].updateFromHpCalParams(p, true, /*snapPreamp=*/true, true, 0.0f);
        hpCalSwapFade_ = transitionFadeTotal_;
        lastHpCalProfileEpoch_ = p.hpCalProfileEpoch;
    } else if (effectiveHpCalOn) {
        if (hpCalSwapFade_ > 0) {
            const int nextBank = 1 - hpCalActiveBank_;
            hpCalEq_[nextBank].updateFromHpCalParams(p, true, false, true, 0.0f);
        } else {
            hpCalEq_[hpCalActiveBank_].updateFromHpCalParams(p, true, false, true, 0.0f);
        }
    } else {
        // ON -> OFF fade-out: keep active bank filtering at current coefficients while hpCalWetMix_ ramps -> 0
        hpCalSwapFade_ = 0;
    }
    lastHpCalEffectiveOn_ = effectiveHpCalOn;

    // Fast path: steady-state in-place processing directly on chBufs (0 memcpy round-trips!).
    // Also skips cleanly on flat 0 dB EQ via EqBank::process early return.
    if (effectiveHpCalOn && hpCalSwapFade_ == 0 && hpCalWetMix_ == 1.0f) {
        bool aliased = false;
        for (int a = 0; a < eqCh && !aliased; ++a) {
            for (int b = a + 1; b < eqCh; ++b) {
                if (chBufs[a] == chBufs[b]) { aliased = true; break; }
            }
        }
        if (!aliased) {
            hpCalEq_[hpCalActiveBank_].process(chBufs, eqCh, kBlockSize);
            return;
        }
    }

    for (int c = 0; c < eqCh; ++c) {
        std::memcpy(hpCalWork_[c].data(), chBufs[c], sizeof(float) * kBlockSize);
    }

    if (hpCalSwapFade_ > 0) {
        for (int c = 0; c < eqCh; ++c) {
            std::memcpy(hpCalAlt_[c].data(), chBufs[c], sizeof(float) * kBlockSize);
        }

        const int nextBank = 1 - hpCalActiveBank_;
        hpCalEq_[hpCalActiveBank_].process(hpCalWorkPtrs_.data(), eqCh, kBlockSize);
        hpCalEq_[nextBank].process(hpCalAltPtrs_.data(), eqCh, kBlockSize);

        const float invTotal = 1.0f / static_cast<float>(transitionFadeTotal_);
        for (int i = 0; i < kBlockSize; ++i) {
            const float t = (hpCalSwapFade_ > 0)
                ? (1.0f - static_cast<float>(hpCalSwapFade_) * invTotal)
                : 1.0f;
            if (hpCalSwapFade_ > 0) --hpCalSwapFade_;
            for (int c = 0; c < eqCh; ++c) {
                hpCalWork_[c][i] = hpCalWork_[c][i] + t * (hpCalAlt_[c][i] - hpCalWork_[c][i]);
            }
        }
        if (hpCalSwapFade_ == 0) {
            hpCalActiveBank_ = nextBank;
        }
    } else {
        hpCalEq_[hpCalActiveBank_].process(hpCalWorkPtrs_.data(), eqCh, kBlockSize);
    }

    const float tgtHpMix = effectiveHpCalOn ? 1.0f : 0.0f;
    if (hpCalWetMix_ == 1.0f && tgtHpMix == 1.0f) {
        for (int c = 0; c < eqCh; ++c) {
            std::memcpy(chBufs[c], hpCalWork_[c].data(), sizeof(float) * kBlockSize);
        }
    } else {
        const float step = 1.0f / static_cast<float>(transitionFadeTotal_);
        for (int i = 0; i < kBlockSize; ++i) {
            if (hpCalWetMix_ < tgtHpMix) hpCalWetMix_ = std::min(tgtHpMix, hpCalWetMix_ + step);
            else if (hpCalWetMix_ > tgtHpMix) hpCalWetMix_ = std::max(tgtHpMix, hpCalWetMix_ - step);
            for (int c = 0; c < eqCh; ++c) {
                chBufs[c][i] = chBufs[c][i] + hpCalWetMix_ * (hpCalWork_[c][i] - chBufs[c][i]);
            }
        }
        if (!effectiveHpCalOn && hpCalWetMix_ <= 0.0f) {
            hpCalEq_[0].reset();
            hpCalEq_[1].reset();
        }
    }
}

void SpatialEngine::applyFlavorEq(float* const* chBufs, int numCh, const SpatialParams& p) noexcept {
    // Orthogonal Stage-B Scene Flavor / Manual Pro-Q EQ (dual-bank 10 ms clickless swap!).
    // Works on BOTH Headphones and Home Theater speakers; reuses hpCalWork_/hpCalAlt_ sequentially (0 extra stack!).
    const int eqCh = std::clamp(numCh, 1, kMaxCh);
    const float userPre = std::isfinite(p.flavorUserPreampDb) ? p.flavorUserPreampDb : 0.0f;
    const bool effectiveOn = !p.eqMasterBypass && p.flavorEqEnabled &&
                             (p.flavorPeqCount > 0 || std::abs(userPre) > 0.01f);

    if (!effectiveOn && flavorWetMix_ <= 0.0f) {
        if (lastFlavorEffectiveOn_ || flavorSwapFade_ > 0) {
            flavorEq_[0].reset();
            flavorEq_[1].reset();
            flavorSwapFade_ = 0;
            lastFlavorEffectiveOn_ = false;
        }
        lastFlavorProfileEpoch_ = p.flavorProfileEpoch;
        return;
    }

    // Pure LTI filtering ONLY (0.0 dB external preamp) — single unified post-EQ preamp runs in applyUnifiedPostEqPreamp!
    if (effectiveOn && !lastFlavorEffectiveOn_) {
        const bool coldStart = (flavorWetMix_ <= 1e-5f);
        if (coldStart) flavorEq_[flavorActiveBank_].reset();
        flavorEq_[flavorActiveBank_].updateFromPeqSlots(
            p.flavorPeq, p.flavorPeqCount, 1.0f, userPre, true, /*snapPreamp=*/coldStart, true, 0.0f);
        flavorSwapFade_ = 0;
        lastFlavorProfileEpoch_ = p.flavorProfileEpoch;
    } else if (effectiveOn && flavorSwapFade_ == 0 && p.flavorProfileEpoch != lastFlavorProfileEpoch_) {
        const int nextBank = 1 - flavorActiveBank_;
        flavorEq_[nextBank].reset();
        flavorEq_[nextBank].updateFromPeqSlots(
            p.flavorPeq, p.flavorPeqCount, 1.0f, userPre, true, /*snapPreamp=*/true, true, 0.0f);
        flavorSwapFade_ = transitionFadeTotal_;
        lastFlavorProfileEpoch_ = p.flavorProfileEpoch;
    } else if (effectiveOn) {
        const int dstIdx = (flavorSwapFade_ > 0) ? (1 - flavorActiveBank_) : flavorActiveBank_;
        flavorEq_[dstIdx].updateFromPeqSlots(
            p.flavorPeq, p.flavorPeqCount, 1.0f, userPre, true, false, true, 0.0f);
    } else {
        flavorSwapFade_ = 0;
    }
    lastFlavorEffectiveOn_ = effectiveOn;

    if (effectiveOn && flavorSwapFade_ == 0 && flavorWetMix_ == 1.0f) {
        bool aliased = false;
        for (int a = 0; a < eqCh && !aliased; ++a)
            for (int b = a + 1; b < eqCh; ++b)
                if (chBufs[a] == chBufs[b]) { aliased = true; break; }
        if (!aliased) {
            flavorEq_[flavorActiveBank_].process(chBufs, eqCh, kBlockSize);
            return;
        }
    }

    for (int c = 0; c < eqCh; ++c) {
        std::memcpy(hpCalWork_[c].data(), chBufs[c], sizeof(float) * kBlockSize);
    }
    if (flavorSwapFade_ > 0) {
        for (int c = 0; c < eqCh; ++c) {
            std::memcpy(hpCalAlt_[c].data(), chBufs[c], sizeof(float) * kBlockSize);
        }
        const int nextBank = 1 - flavorActiveBank_;
        flavorEq_[flavorActiveBank_].process(hpCalWorkPtrs_.data(), eqCh, kBlockSize);
        flavorEq_[nextBank].process(hpCalAltPtrs_.data(), eqCh, kBlockSize);

        const float invTotal = 1.0f / static_cast<float>(transitionFadeTotal_);
        for (int i = 0; i < kBlockSize; ++i) {
            const float t = (flavorSwapFade_ > 0) ? (1.0f - static_cast<float>(flavorSwapFade_) * invTotal) : 1.0f;
            if (flavorSwapFade_ > 0) --flavorSwapFade_;
            for (int c = 0; c < eqCh; ++c) {
                hpCalWork_[c][i] = hpCalWork_[c][i] + t * (hpCalAlt_[c][i] - hpCalWork_[c][i]);
            }
        }
        if (flavorSwapFade_ == 0) flavorActiveBank_ = nextBank;
    } else {
        flavorEq_[flavorActiveBank_].process(hpCalWorkPtrs_.data(), eqCh, kBlockSize);
    }

    const float tgtMix = effectiveOn ? 1.0f : 0.0f;
    if (flavorWetMix_ == 1.0f && tgtMix == 1.0f) {
        for (int c = 0; c < eqCh; ++c) std::memcpy(chBufs[c], hpCalWork_[c].data(), sizeof(float) * kBlockSize);
    } else {
        const float step = 1.0f / static_cast<float>(transitionFadeTotal_);
        for (int i = 0; i < kBlockSize; ++i) {
            if (flavorWetMix_ < tgtMix) flavorWetMix_ = std::min(tgtMix, flavorWetMix_ + step);
            else if (flavorWetMix_ > tgtMix) flavorWetMix_ = std::max(tgtMix, flavorWetMix_ - step);
            for (int c = 0; c < eqCh; ++c) {
                chBufs[c][i] = chBufs[c][i] + flavorWetMix_ * (hpCalWork_[c][i] - chBufs[c][i]);
            }
        }
        if (!effectiveOn && flavorWetMix_ <= 0.0f) {
            flavorEq_[0].reset();
            flavorEq_[1].reset();
        }
    }
}

void SpatialEngine::applyUnifiedPostEqPreamp(float* const* chBufs, int numCh, const SpatialParams& p,
                                             bool homeTheaterOut, HearingTestRouteState htRoute,
                                             bool spatialActiveForHpCal) noexcept {
    const int eqCh = std::clamp(numCh, 1, kMaxCh);
    const float flvUserRaw = std::isfinite(p.flavorUserPreampDb) ? std::clamp(p.flavorUserPreampDb, -12.0f, 12.0f) : 0.0f;
    const float hpUserRaw  = std::isfinite(p.hpCalUserPreampDb) ? std::clamp(p.hpCalUserPreampDb, -12.0f, 12.0f) : 0.0f;
    const bool bypassForHt = homeTheaterOut && p.hpCalBypassInHomeTheater;
    const bool pausedForSpatial = p.hpCalBypassInHomeTheater && p.hpCalOnlyWhenSpatialOn && !spatialActiveForHpCal;

    const bool effectiveFlavorOn = !p.eqMasterBypass && p.flavorEqEnabled &&
                                   (p.flavorPeqCount > 0 || std::abs(flvUserRaw) > 0.01f);
    const bool effectiveHpCalOn = !p.eqMasterBypass && p.hpCalEqEnabled &&
                                  (p.hpCalPeqCount > 0 || std::abs(hpUserRaw) > 0.01f ||
                                   (!p.eqAutoLoudnessEnabled && std::abs(flvUserRaw) > 0.01f)) &&
                                  !bypassForHt && !pausedForSpatial;

    // HearingTest isolation: AuditionPreview & Clinical tones are injected AFTER flavorEq_,
    // so they never pass through flavorEq_; Clinical audiometry ALWAYS retains Headphone AutoEq
    // equal-loudness (-19 LUFS calibration invariant) and excludes user Preamp!
    const bool includeFlavor = effectiveFlavorOn && (htRoute == HearingTestRouteState::None);
    const bool includeHp     = effectiveHpCalOn;
    const bool useAutoLoudness = p.eqAutoLoudnessEnabled || (htRoute == HearingTestRouteState::Clinical);
    float combinedUserPre = 0.0f;
    if ((includeFlavor || includeHp) && htRoute == HearingTestRouteState::None) {
        combinedUserPre += flvUserRaw;
    }
    if (includeHp && htRoute != HearingTestRouteState::Clinical) {
        combinedUserPre += hpUserRaw;
    }
    combinedUserPre = std::clamp(combinedUserPre, -12.0f, 12.0f);
    if (combinedUserPre == 0.0f) combinedUserPre = 0.0f;

    float targetDb = 0.0f;
    if (includeFlavor || includeHp) {
        auto fnvMix = [](const void* data, size_t n, uint64_t seed) noexcept -> uint64_t {
            const auto* b = static_cast<const uint8_t*>(data);
            uint64_t h = seed;
            for (size_t i = 0; i < n; ++i) {
                h ^= static_cast<uint64_t>(b[i]);
                h *= 1099511628211ULL;
            }
            return h;
        };
        const int flvCnt = includeFlavor ? std::clamp(p.flavorPeqCount, 0, kMaxCustomPeqBands) : 0;
        const int hpCnt  = includeHp ? std::clamp(p.hpCalPeqCount, 0, kMaxCustomPeqBands) : 0;
        float hpStr = std::isfinite(p.hpCalEqStrength) ? std::clamp(p.hpCalEqStrength, 0.0f, 1.0f) : 1.0f;
        if (hpStr == 0.0f) hpStr = 0.0f;
        uint64_t h = 14695981039346656037ULL;
        h = fnvMix(&sampleRate_, sizeof(sampleRate_), h);
        h = fnvMix(&includeFlavor, sizeof(includeFlavor), h);
        h = fnvMix(&includeHp, sizeof(includeHp), h);
        h = fnvMix(&useAutoLoudness, sizeof(useAutoLoudness), h);
        h = fnvMix(&combinedUserPre, sizeof(combinedUserPre), h);
        h = fnvMix(&flvCnt, sizeof(flvCnt), h);
        h = fnvMix(&hpCnt, sizeof(hpCnt), h);
        h = fnvMix(&hpStr, sizeof(hpStr), h);
        auto hashBand = [&](const PeqBandSpec& b) noexcept {
            float fc = b.freqHz == 0.0f ? 0.0f : b.freqHz;
            float gn = b.gainDb == 0.0f ? 0.0f : b.gainDb;
            float qv = b.q == 0.0f ? 0.0f : b.q;
            h = fnvMix(&b.enabled, sizeof(b.enabled), h);
            h = fnvMix(&b.type, sizeof(b.type), h);
            h = fnvMix(&fc, sizeof(fc), h);
            h = fnvMix(&gn, sizeof(gn), h);
            h = fnvMix(&qv, sizeof(qv), h);
        };
        if (useAutoLoudness) {
            for (int i = 0; i < flvCnt; ++i) hashBand(p.flavorPeq[i]);
            for (int i = 0; i < hpCnt; ++i)  hashBand(p.hpCalPeq[i]);
        }

        if (!unifiedPreampHashValid_ || h != unifiedPreampHash_) {
            if (useAutoLoudness) {
                EqBank::computeCombinedPeqPreampBreakdown(
                    includeFlavor ? p.flavorPeq : nullptr, flvCnt, 1.0f,
                    includeHp ? p.hpCalPeq : nullptr, hpCnt, hpStr,
                    combinedUserPre, static_cast<double>(sampleRate_),
                    cachedUnifiedAutoDb_, cachedUnifiedTotalDb_);
            } else {
                cachedUnifiedAutoDb_ = 0.0f;
                cachedUnifiedTotalDb_ = combinedUserPre;
            }
            unifiedPreampHash_ = h;
            unifiedPreampHashValid_ = true;
        }
        targetDb = cachedUnifiedTotalDb_;
    }

    meters_.hpCalAutoPreampDb.store(includeHp ? targetDb : 0.0f, std::memory_order_relaxed);
    meters_.flavorAutoPreampDb.store(includeFlavor ? targetDb : 0.0f, std::memory_order_relaxed);

    if (std::abs(targetDb - unifiedPreampTargetDb_) > 1e-4f) {
        unifiedPreampStartDb_ = unifiedPreampDb_;
        unifiedPreampTargetDb_ = targetDb;
        unifiedPreampRampRem_ = std::max(1, transitionFadeTotal_);
    }

    // Bit-exact zero-overhead bypass when settled at 0.0 dB unity!
    if (unifiedPreampRampRem_ == 0 && std::abs(unifiedPreampDb_) < 1e-6f) {
        return;
    }

    if (unifiedPreampRampRem_ == 0) {
        const float g = unifiedPreampGain_;
        for (int c = 0; c < eqCh; ++c) {
            float* dst = chBufs[c];
            for (int i = 0; i < kBlockSize; ++i) dst[i] *= g;
        }
        return;
    }

    const int rampTotal = std::max(1, transitionFadeTotal_);
    const double dbStep = static_cast<double>(unifiedPreampTargetDb_ - unifiedPreampStartDb_) /
                          static_cast<double>(rampTotal);
    const double gMul = std::pow(10.0, dbStep * 0.05);
    double curG = std::pow(10.0, static_cast<double>(unifiedPreampDb_) * 0.05);
    for (int i = 0; i < kBlockSize; ++i) {
        if (unifiedPreampRampRem_ > 0) {
            --unifiedPreampRampRem_;
            if (unifiedPreampRampRem_ == 0) {
                unifiedPreampDb_ = unifiedPreampTargetDb_;
                curG = (std::abs(unifiedPreampDb_) < 1e-6f)
                           ? 1.0
                           : std::pow(10.0, static_cast<double>(unifiedPreampDb_) * 0.05);
                unifiedPreampGain_ = static_cast<float>(curG);
            } else {
                unifiedPreampDb_ = static_cast<float>(static_cast<double>(unifiedPreampDb_) + dbStep);
                curG *= gMul;
            }
        }
        const float gf = static_cast<float>(curG);
        for (int c = 0; c < eqCh; ++c) {
            chBufs[c][i] *= gf;
        }
    }
    if (unifiedPreampRampRem_ > 0) {
        unifiedPreampGain_ = static_cast<float>(curG);
    }
}

void SpatialEngine::processStereoBlock(const float* inL, const float* inR,
                                       float* outL, float* outR) noexcept {
    const float* inPtrs[2] = {inL, inR};
    float* outPtrs[2] = {outL, outR};
    processBlock(inPtrs, 2, outPtrs, 2);
}

void SpatialEngine::processBlock(const float* const* inCh, int numInCh,
                                 float* const* outCh, int numOutCh) noexcept {
    const SpatialParams& p = paramsBuf_.read();
    activeParams_ = p;

    const int nIn = std::clamp(numInCh, 1, kMaxCh);
    const int nOut = std::clamp(numOutCh, 1, kMaxCh);

    // 1. Copy inputs to local scratch & track per-sample raw pre-DSP peak across all input channels
    //    (drives feedback runaway breaker strictly on raw capture signal, never falsely tripping on EQ/Preamp boosts!)
    rawInPeak_.fill(0.0f);
    for (int c = 0; c < nIn; ++c) {
        std::memcpy(workIn_[c].data(), inCh[c], sizeof(float) * kBlockSize);
        for (int i = 0; i < kBlockSize; ++i) {
            const float v = workIn_[c][i];
            const float a = std::isfinite(v) ? std::abs(v) : 0.0f;
            if (a > rawInPeak_[i]) rawInPeak_[i] = a;
        }
    }
    if (nIn == 1) {
        std::memcpy(workIn_[1].data(), inCh[0], sizeof(float) * kBlockSize);
    }
    for (int c = std::max(nIn, 2); c < kMaxCh; ++c) {
        std::memset(workIn_[c].data(), 0, sizeof(float) * kBlockSize);
    }

    // 2. Sticky 2.0 vs 5.1/7.1 input detection (run BEFORE input metering so C/Surround/LFE-only audio registers!)
    updateInputDetector(workInPtrs_.data(), nIn, p);
    meters_.activeNativeSurround.store(detectedNativeSurround_ ? 1 : 0, std::memory_order_relaxed);

    float pkInL = 0.0f, pkInR = 0.0f;
    double sqIn = 0.0;
    if (detectedNativeSurround_) {
        downmixSurroundBS775(workInPtrs_.data(), nIn, preObrDryL_.data(), preObrDryR_.data(), kBlockSize);
        for (int i = 0; i < kBlockSize; ++i) {
            const float l = preObrDryL_[i];
            const float r = preObrDryR_[i];
            pkInL = std::max(pkInL, std::abs(l));
            pkInR = std::max(pkInR, std::abs(r));
            sqIn += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
        }
    } else {
        for (int i = 0; i < kBlockSize; ++i) {
            const float l = workIn_[0][i];
            const float r = workIn_[1][i];
            pkInL = std::max(pkInL, std::abs(l));
            pkInR = std::max(pkInR, std::abs(r));
            sqIn += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
        }
    }
    inRmsAcc_ = 0.85f * inRmsAcc_ + 0.15f * static_cast<float>(sqIn / kBlockSize);

    const bool homeTheaterOut = (p.outputTarget != OutputTarget::Headphones && nOut >= 6);
    const bool workshopActive = p.workshopEnabled;
    const bool useCustom3OA = !homeTheaterOut &&
                              (p.pinnaProfileId == static_cast<int>(PinnaProfileId::CustomWav)) &&
                              customSofa3OA_.hasReadySlotRt() &&
                              (workshopActive || (!detectedNativeSurround_ && p.engineMode == EngineMode::WideStage3OA));
    const bool useDiscretePinna = !homeTheaterOut && !workshopActive && !useCustom3OA && (p.pinnaProfileId != 0);
    meters_.workshopActive.store(workshopActive ? 1 : 0, std::memory_order_relaxed);
    meters_.activePinnaDiscrete.store(useDiscretePinna ? 1 : 0, std::memory_order_relaxed);
    meters_.activeCustom3OA.store(useCustom3OA ? 1 : 0, std::memory_order_relaxed);

    auto syncLastTrackersSilently = [&](bool adjActive) noexcept {
        lastEngineMode_ = p.engineMode;
        lastLatencyMode_ = p.latencyMode;
        lastRoomProfile_ = p.roomProfile;
        lastOutputTarget_ = p.outputTarget;
        lastNativeSurround_ = detectedNativeSurround_;
        lastDetectedIs51_ = detectedIs51_;
        lastNativeLfeDryBypass_ = p.nativeLfeDryBypass;
        lastWorkshopActive_ = workshopActive;
        lastUseDiscretePinna_ = useDiscretePinna;
        lastUseCustom3OA_ = useCustom3OA;
        lastUseAdjustableRoom_ = adjActive;
    };

    // Hard Bypass (skips EQ + Spatial + Leveler + hpCalEq + flavorEq + personalHearing, keeps only hidden safety limiter)
    if (p.bypassAllEffects) {
        spatialState_ = SpatialBypassState::DirectSleep;
        spatialWetMix_ = 0.0f;
        spatialWarmupRem_ = 0;
        spatialStateInited_ = true;
        workshopWakeupPendingReconcile_ = false;
        transitionFadeSamples_ = 0;
        clearDirtySpatializersRt();
        syncLastTrackersSilently(false);
        if (lastHpCalEffectiveOn_ || hpCalWetMix_ > 0.0f || hpCalSwapFade_ > 0) {
            hpCalEq_[0].reset();
            hpCalEq_[1].reset();
            hpCalWetMix_ = 0.0f;
            hpCalSwapFade_ = 0;
            lastHpCalEffectiveOn_ = false;
        }
        if (lastFlavorEffectiveOn_ || flavorWetMix_ > 0.0f || flavorSwapFade_ > 0) {
            flavorEq_[0].reset();
            flavorEq_[1].reset();
            flavorWetMix_ = 0.0f;
            flavorSwapFade_ = 0;
            lastFlavorEffectiveOn_ = false;
        }
        unifiedPreampDb_ = 0.0f;
        unifiedPreampStartDb_ = 0.0f;
        unifiedPreampTargetDb_ = 0.0f;
        unifiedPreampGain_ = 1.0f;
        unifiedPreampRampRem_ = 0;
        unifiedPreampHashValid_ = false;
        personalHearing_.reset();
        hearingTestGen_.stopImmediate();
        radarAudition_.cancel();
        if (detectedNativeSurround_ && nOut == 2 && nIn >= 6) {
            downmixSurroundBS775(workInPtrs_.data(), nIn, outCh[0], outCh[1], kBlockSize);
        } else {
            for (int c = 0; c < nOut; ++c) {
                if (c < std::max(nIn, 2)) {
                    std::memcpy(outCh[c], workIn_[c].data(), sizeof(float) * kBlockSize);
                } else {
                    std::memset(outCh[c], 0, sizeof(float) * kBlockSize);
                }
            }
        }
        limiter_.process(outCh, nOut, kBlockSize, true, rawInPeak_.data());
        float pkOutL = 0.0f, pkOutR = 0.0f;
        double sqOut = 0.0;
        for (int i = 0; i < kBlockSize; ++i) {
            const float l = outCh[0][i];
            const float r = (nOut >= 2) ? outCh[1][i] : l;
            pkOutL = std::max(pkOutL, std::abs(l));
            pkOutR = std::max(pkOutR, std::abs(r));
            sqOut += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
        }
        outRmsAcc_ = 0.85f * outRmsAcc_ + 0.15f * static_cast<float>(sqOut / kBlockSize);
        meters_.inPeakL.store(pkInL, std::memory_order_relaxed);
        meters_.inPeakR.store(pkInR, std::memory_order_relaxed);
        meters_.outPeakL.store(pkOutL, std::memory_order_relaxed);
        meters_.outPeakR.store(pkOutR, std::memory_order_relaxed);
        meters_.inRmsDb.store(10.0f * std::log10(std::max(inRmsAcc_, 1e-10f)), std::memory_order_relaxed);
        meters_.outRmsDb.store(10.0f * std::log10(std::max(outRmsAcc_, 1e-10f)), std::memory_order_relaxed);
        meters_.limiterGrDb.store(limiter_.lastGainReductionDb(), std::memory_order_relaxed);
        meters_.feedbackTripped.store(limiter_.isFeedbackTripped() ? 1 : 0, std::memory_order_relaxed);
        meters_.hpCalAutoPreampDb.store(0.0f, std::memory_order_relaxed);
        meters_.flavorAutoPreampDb.store(0.0f, std::memory_order_relaxed);
        const int limLat = limiter_.latencySamples();
        meters_.algoLatencySamples.store(limLat, std::memory_order_relaxed);
        rtAlgoLatencySamples_.store(limLat, std::memory_order_relaxed);
        rtLatencyValid_.store(true, std::memory_order_release);
        for (int s = 0; s < kRadarSectors; ++s) {
            meters_.radarSector[s].store(0.0f, std::memory_order_relaxed);
        }
        return;
    }

    // 2.5 Cold-startup FSM init & 5-state Win+Alt+V Low-Latency Direct Passthrough entry gate
    //     Evaluated BEFORE adjustableRoom_.prepareBlockRt() so DirectSleep never consumes pending room slots!
    const bool htPureNativePassthrough = homeTheaterOut && !workshopActive && detectedNativeSurround_;
    if (!spatialStateInited_) {
        spatialStateInited_ = true;
        if (!p.spatialEnabled) {
            spatialState_ = SpatialBypassState::DirectSleep;
            spatialWetMix_ = 0.0f;
            spatialWarmupRem_ = 0;
            workshopWakeupPendingReconcile_ = false;
            transitionFadeSamples_ = 0;
            syncLastTrackersSilently(false);
        } else {
            spatialState_ = SpatialBypassState::Active;
            spatialWetMix_ = 1.0f;
            spatialWarmupRem_ = 0;
            workshopWakeupPendingReconcile_ = false;
        }
    }

    bool justWokeFromSleep = false;
    switch (spatialState_) {
        case SpatialBypassState::Active:
            if (!p.spatialEnabled) {
                if (htPureNativePassthrough) {
                    spatialState_ = SpatialBypassState::DirectSleep;
                    spatialWetMix_ = 0.0f;
                } else {
                    spatialState_ = SpatialBypassState::FadingToDirect;
                }
            }
            break;
        case SpatialBypassState::FadingToDirect:
            if (p.spatialEnabled) {
                if (htPureNativePassthrough) {
                    spatialState_ = SpatialBypassState::Active;
                    spatialWetMix_ = 1.0f;
                } else {
                    spatialState_ = SpatialBypassState::FadingToActive;
                }
            } else if (htPureNativePassthrough) {
                spatialState_ = SpatialBypassState::DirectSleep;
                spatialWetMix_ = 0.0f;
            } else if (p.outputTarget != lastOutputTarget_) {
                resetPostChainForTargetSwitch();
                clearDirtySpatializersRt();
                syncLastTrackersSilently(false);
                transitionFadeSamples_ = 0;
                spatialState_ = SpatialBypassState::DirectSleep;
                spatialWetMix_ = 0.0f;
            }
            break;
        case SpatialBypassState::DirectSleep:
            if (!p.spatialEnabled) {
                if (p.outputTarget != lastOutputTarget_) {
                    resetPostChainForTargetSwitch();
                }
                clearDirtySpatializersRt();
                syncLastTrackersSilently(false);
                transitionFadeSamples_ = 0;
            } else {
                if (p.outputTarget != lastOutputTarget_) {
                    resetPostChainForTargetSwitch();
                }
                if (htPureNativePassthrough) {
                    clearDirtySpatializersRt();
                    syncLastTrackersSilently(false);
                    transitionFadeSamples_ = 0;
                    spatialState_ = SpatialBypassState::Active;
                    spatialWetMix_ = 1.0f;
                } else {
                    justWokeFromSleep = true;
                    spatialState_ = SpatialBypassState::WarmingToActive;
                    clearDirtySpatializersRt();
                    // Adopt any pending pinna/.sofa slots built during sleep BEFORE reading activeMetricsRt()!
                    if (useDiscretePinna) {
                        discreteConvolver_.resetRtState();
                    }
                    if (useCustom3OA) {
                        customSofa3OA_.resetRtState();
                    }
                    syncLastTrackersSilently(false);
                    transitionFadeSamples_ = 0;
                }
            }
            break;
        case SpatialBypassState::WarmingToActive:
            if (!p.spatialEnabled) {
                if (p.outputTarget != lastOutputTarget_) {
                    resetPostChainForTargetSwitch();
                }
                spatialState_ = SpatialBypassState::DirectSleep;
                spatialWetMix_ = 0.0f;
                spatialWarmupRem_ = 0;
                workshopWakeupPendingReconcile_ = false;
                transitionFadeSamples_ = 0;
                clearDirtySpatializersRt();
                syncLastTrackersSilently(false);
            } else if (htPureNativePassthrough) {
                if (p.outputTarget != lastOutputTarget_) {
                    resetPostChainForTargetSwitch();
                }
                clearDirtySpatializersRt();
                syncLastTrackersSilently(false);
                transitionFadeSamples_ = 0;
                spatialState_ = SpatialBypassState::Active;
                spatialWetMix_ = 1.0f;
                spatialWarmupRem_ = 0;
                workshopWakeupPendingReconcile_ = false;
            }
            break;
        case SpatialBypassState::FadingToActive:
            if (!p.spatialEnabled) {
                if (htPureNativePassthrough) {
                    spatialState_ = SpatialBypassState::DirectSleep;
                    spatialWetMix_ = 0.0f;
                } else {
                    spatialState_ = SpatialBypassState::FadingToDirect;
                }
            } else if (htPureNativePassthrough) {
                spatialState_ = SpatialBypassState::Active;
                spatialWetMix_ = 1.0f;
            }
            break;
    }

    // 3. Graphic EQ / Custom PEQ (runs in all 5 states; fast-skipped when OFF and settled to unity!)
    if (p.eqEnabled || !eq_.isBitExactBypassed()) {
        const float eqPreampDb = eq_.updateFromParams(p);
        meters_.eqAutoPreampDb.store(eqPreampDb, std::memory_order_relaxed);
        eq_.process(workInPtrs_.data(), detectedNativeSurround_ ? nIn : 2, kBlockSize);
    }

    // Save pre-OBR dry stereo for (a) Volume Leveler silence sidechain gate and (b) Win+Alt+V low-latency direct passthrough.
    // For native 5.1/7.1 inputs, perform ITU-R BS.775 downmix so C/SL/SR/RL/RR/LFE are NEVER dropped on Bypass!
    if (detectedNativeSurround_) {
        downmixSurroundBS775(workInPtrs_.data(), nIn, preObrDryL_.data(), preObrDryR_.data(), kBlockSize);
    } else {
        std::memcpy(preObrDryL_.data(), workIn_[0].data(), sizeof(float) * kBlockSize);
        std::memcpy(preObrDryR_.data(), workIn_[1].data(), sizeof(float) * kBlockSize);
    }

    auto audRadarSector = [](int winCh) noexcept -> int {
        switch (winCh) {
            case 0: return 3;   // FL (+30°)
            case 1: return 29;  // FR (-30°)
            case 2: return 0;   // C  (0°)
            case 4: return 12;  // RL (+135°)
            case 5: return 20;  // RR (-135°)
            case 6: return 8;   // SL (+90°)
            case 7: return 24;  // SR (-90°)
            default: return 0;
        }
    };
    auto audAzDeg = [](int winCh) noexcept -> float {
        switch (winCh) {
            case 0: return +30.0f;
            case 1: return -30.0f;
            case 2: return 0.0f;
            case 4: return +135.0f;
            case 5: return -135.0f;
            case 6: return +90.0f;
            case 7: return -90.0f;
            default: return 0.0f;
        }
    };

    const bool isDirectSleep = (spatialState_ == SpatialBypassState::DirectSleep);

    AdjustableRoomMetrics adjMetrics{};
    bool useAdjustableRoom = false;
    int obrPeak = 0;
    int activeLfDelay = 0;
    float activeLfGain = 0.60f;
    int upmixLatency = 0;
    int spatialTotalDelay = 0;
    int audCh = -1;

    if (!isDirectSleep) {
        VirtualRoom adjVr = p.virtualRoom;
        RoomProfile adjProf = p.roomProfile;
        float adjDistM = p.listeningDistanceM;
        bool wantAdjustableRoom = false;
        if (!homeTheaterOut && !useCustom3OA && !useDiscretePinna) {
            if (workshopActive) {
                workshop_.desiredRoomSpec(adjVr, adjProf, adjDistM);
                wantAdjustableRoom = !isNativeObrRoomPath(adjVr, adjProf, adjDistM);
            } else {
                wantAdjustableRoom = !isNativeObrRoomPath(p.virtualRoom, p.roomProfile, p.listeningDistanceM);
            }
        }
        const int wantDistCm = quantizeListeningDistanceCm(adjVr, adjDistM);
        useAdjustableRoom = adjustableRoom_.prepareBlockRt(
            wantAdjustableRoom, adjVr, adjProf, wantDistCm,
            lastUseAdjustableRoom_, adjMetrics);
        if (useAdjustableRoom) dirtyAdjustableRoom_ = true;

        const bool nativeLfeToggle = detectedNativeSurround_ && !homeTheaterOut && !workshopActive &&
                                     (p.nativeLfeDryBypass != lastNativeLfeDryBypass_);
        const bool workshopToggle = (workshopActive != lastWorkshopActive_);
        const bool ws51Swap = workshopActive && detectedNativeSurround_ && (detectedIs51_ != lastDetectedIs51_);
        const bool custom3OAToggle = (useCustom3OA != lastUseCustom3OA_);
        const bool discreteToggle = (useDiscretePinna != lastUseDiscretePinna_);
        const bool adjustableToggle = (useAdjustableRoom != lastUseAdjustableRoom_);
        const bool roomProfileTransition = (p.roomProfile != lastRoomProfile_) &&
                                           !(useAdjustableRoom && lastUseAdjustableRoom_);
        const bool anyTopologyChange =
            (p.engineMode != lastEngineMode_ || p.latencyMode != lastLatencyMode_ ||
             roomProfileTransition || p.outputTarget != lastOutputTarget_ ||
             detectedNativeSurround_ != lastNativeSurround_ || nativeLfeToggle || workshopToggle ||
             ws51Swap || discreteToggle || custom3OAToggle || adjustableToggle);

        bool needComputeWarmup = justWokeFromSleep;
        if (justWokeFromSleep) {
            lastUseAdjustableRoom_ = useAdjustableRoom;
        } else if (spatialState_ == SpatialBypassState::FadingToDirect) {
            // Defer non-outputTarget spatializer resets until DirectSleep (<=10 ms) to prevent mid-fadeout step clicks!
            lastUseAdjustableRoom_ = useAdjustableRoom;
            lastRoomProfile_ = p.roomProfile;
        } else if (spatialState_ == SpatialBypassState::WarmingToActive) {
            if (anyTopologyChange) {
                if (p.outputTarget != lastOutputTarget_) {
                    resetPostChainForTargetSwitch();
                }
                clearDirtySpatializersRt();
                if (useDiscretePinna) discreteConvolver_.resetRtState();
                if (useCustom3OA) customSofa3OA_.resetRtState();
                useAdjustableRoom = adjustableRoom_.prepareBlockRt(
                    wantAdjustableRoom, adjVr, adjProf, wantDistCm,
                    /*wasUsingAdjustable=*/false, adjMetrics);
                if (useAdjustableRoom) dirtyAdjustableRoom_ = true;
                syncLastTrackersSilently(useAdjustableRoom);
                transitionFadeSamples_ = 0;
                needComputeWarmup = true;
            } else {
                lastRoomProfile_ = p.roomProfile;
            }
        } else if (anyTopologyChange) {
            // Active / FadingToActive: exact existing discrete transition handling (0 alloc!)
            if (roomProfileTransition) {
                obrPool_.clearProfileState(p.roomProfile);
                bassGainInited_ = false;
            }
            if (adjustableToggle) {
                obrPool_.clearAllStates();
                if (!useAdjustableRoom) adjustableRoom_.resetRtState();
                directDrainBlocks_ = 0;
                nativeDirectDrainBlocks_ = 0;
                bassGainInited_ = false;
            }
            if (discreteToggle || custom3OAToggle) {
                obrPool_.clearAllStates();
                discreteConvolver_.resetRtState();
                if (customSofa3OA_.hasReadySlotRt()) customSofa3OA_.resetRtState();
                const int lm = std::clamp(static_cast<int>(p.latencyMode), 0, 2);
                upmixers_[lm].reset();
                lr4_.reset();
                lfeLpf_.reset();
                std::fill(lfeDelayRing_.begin(), lfeDelayRing_.end(), 0.0f);
                lfeDelayWrite_ = 0;
                directDrainBlocks_ = 0;
                nativeDirectDrainBlocks_ = 0;
                bassGainInited_ = false;
            }
            if (workshopToggle) {
                obrPool_.clearAllStates();
                if (useAdjustableRoom) adjustableRoom_.resetRtState();
                workshop_.resetDspStateOnly(detectedNativeSurround_);
                const int lm = std::clamp(static_cast<int>(p.latencyMode), 0, 2);
                upmixers_[lm].reset();
                lr4_.reset();
                directDrainBlocks_ = 0;
                bassGainInited_ = false;
            } else if (p.latencyMode != lastLatencyMode_ || p.engineMode != lastEngineMode_ ||
                       p.outputTarget != lastOutputTarget_ || detectedNativeSurround_ != lastNativeSurround_) {
                const int lm = std::clamp(static_cast<int>(p.latencyMode), 0, 2);
                upmixers_[lm].reset();
                lr4_.reset();
                lfeLpf_.reset();
                std::fill(lfeDelayRing_.begin(), lfeDelayRing_.end(), 0.0f);
                lfeDelayWrite_ = 0;
                directDrainBlocks_ = 0;
                nativeDirectDrainBlocks_ = 0;
                bassGainInited_ = false;
                if (workshopActive && (detectedNativeSurround_ != lastNativeSurround_ || p.outputTarget != lastOutputTarget_)) {
                    workshop_.resetDspStateOnly(detectedNativeSurround_);
                    obrPool_.clearAllStates();
                }
                if (p.outputTarget != lastOutputTarget_) {
                    resetPostChainForTargetSwitch();
                }
            } else if (nativeLfeToggle) {
                lfeLpf_.reset();
                std::fill(lfeDelayRing_.begin(), lfeDelayRing_.end(), 0.0f);
                lfeDelayWrite_ = 0;
            }
            transitionFadeSamples_ = transitionFadeTotal_;
            syncLastTrackersSilently(useAdjustableRoom);
        } else {
            lastRoomProfile_ = p.roomProfile;
        }

        // Compute exact active spatializer latency & bass alignment metrics (Custom3OA / Discrete71 / AdjustableRoom / OBR)
        const CustomSofa3OAMetrics c3oaMetrics = useCustom3OA ? customSofa3OA_.activeMetricsRt() : CustomSofa3OAMetrics{};
        const PinnaSlotMetrics discMetrics = useDiscretePinna ? discreteConvolver_.activeMetricsRt() : PinnaSlotMetrics{};
        obrPeak = homeTheaterOut ? 0
            : (useCustom3OA ? c3oaMetrics.peakDelaySamples
                            : (useDiscretePinna ? discMetrics.peakDelaySamples
                                                : (useAdjustableRoom ? adjMetrics.peakDelaySamples
                                                                     : obrPool_.measuredDirectPeakDelay())));
        activeLfDelay = useCustom3OA ? c3oaMetrics.lowFreqDelaySamples
            : (useDiscretePinna ? discMetrics.lowFreqDelaySamples
                                : (useAdjustableRoom ? adjMetrics.lowFreqDelaySamples
                                                     : obrPool_.measuredLowFreqDelay()));
        activeLfGain = useCustom3OA ? c3oaMetrics.frontalLowFreqGain
            : (useDiscretePinna ? discMetrics.frontalLowFreqGain
                                : (useAdjustableRoom ? adjMetrics.frontalLowFreqGain
                                                     : obrPool_.roomCal(p.roomProfile).frontalLowFreqGain));

        if (workshopActive) {
            upmixLatency = workshop_.currentLatencySamples(detectedNativeSurround_);
        } else if (!detectedNativeSurround_) {
            if (p.engineMode == EngineMode::WideStage3OA || p.engineMode == EngineMode::WideStage71OBR) {
                const int lm = std::clamp(static_cast<int>(p.latencyMode), 0, 2);
                upmixLatency = upmixers_[lm].latencySamples();
            }
#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
            else if (p.engineMode == EngineMode::EaryRef) {
                upmixLatency = earyRef_.latencySamples();
            }
#endif
        }
        spatialTotalDelay = upmixLatency + obrPeak;

        if (needComputeWarmup) {
            const uint32_t wsEpoch = workshopCompileEpoch_.load(std::memory_order_acquire);
            const bool wsScriptChanged = workshopActive && (wsEpoch != lastRtWorkshopEpoch_);
            spatialWarmupRem_ = computeWakeupWarmupSamples(
                p, homeTheaterOut, workshopActive, useAdjustableRoom,
                upmixLatency, obrPeak, activeLfDelay, wsScriptChanged);
            if (workshopActive) {
                assumedWorkshopStft_ = upmixLatency;
                workshopWakeupPendingReconcile_ = true;
                spatialState_ = SpatialBypassState::WarmingToActive;
            } else if (spatialWarmupRem_ > 0) {
                spatialState_ = SpatialBypassState::WarmingToActive;
            } else {
                spatialState_ = SpatialBypassState::FadingToActive;
            }
        }

        // Optional lock-free Radar Virtual Speaker Click-to-Audition burst:
        //  - Headphones FadingToDirect: drain/cancel queued triggers cleanly (0% CPU when idle).
        //  - Headphones WarmingToActive: defer fresh click until FadingToActive so full 20 ms fade-in plays intact!
        if (homeTheaterOut) {
            audCh = radarAudition_.generateBlock(audBuf_.data(), kBlockSize, !hearingTestGen_.isActive());
        } else if (spatialState_ == SpatialBypassState::WarmingToActive) {
            audCh = -1;
        } else if (spatialState_ == SpatialBypassState::FadingToDirect) {
            (void)radarAudition_.generateBlock(audBuf_.data(), kBlockSize, false);
            audCh = -1;
        } else {
            audCh = radarAudition_.generateBlock(audBuf_.data(), kBlockSize,
                                                 !hearingTestGen_.isActive() && p.spatialEnabled);
        }

        // Keep dryRing populated across ALL 4 non-sleep states so VolumeLeveler sidechain is 100% warm on Active entry!
        writeDryDelay(preObrDryL_.data(), preObrDryR_.data(),
                      delayedDryL_.data(), delayedDryR_.data(), spatialTotalDelay);
        dirtyDryRing_ = true;
    } else {
        // DirectSleep: drain/cancel queued Headphone radar clicks (0% CPU); keep Home Theater speaker audition live!
        if (homeTheaterOut) {
            audCh = radarAudition_.generateBlock(audBuf_.data(), kBlockSize, !hearingTestGen_.isActive());
        } else {
            (void)radarAudition_.generateBlock(audBuf_.data(), kBlockSize, false);
            audCh = -1;
        }
    }

    // 4A. Home Theater 5.1 / 7.1 Direct Speaker Output Backend (skips OBR binaural HRTF!)
    if (homeTheaterOut) {
        float radar16[kRadarSectors] = {};
        const float userGain = std::pow(10.0f, p.userTrimDb / 20.0f);
        const float mixStep = 1.0f / static_cast<float>(transitionFadeTotal_);
        constexpr float kHalfPi = 1.5707963267948966f;

        if (isDirectSleep) {
            const int dryChCount = detectedNativeSurround_ ? nIn : 2;
            for (int c = 0; c < nOut; ++c) {
                if (c < dryChCount) {
                    for (int i = 0; i < kBlockSize; ++i) outCh[c][i] = workIn_[c][i] * userGain;
                } else {
                    std::memset(outCh[c], 0, sizeof(float) * kBlockSize);
                }
            }
        } else if (workshopActive) {
            // Spatial Workshop (2.0 Play-A OR 5.1/7.1 Play-A + Play-B!) -> 3OA -> max-rE 5.1/7.1 physical speakers!
            if (detectedNativeSurround_) {
                writeHtDryDelay(nIn, spatialTotalDelay);
                dirtyHtDryRing_ = true;
            }
            WorkshopEngine::BlockOutputInfo wsInfo{};
            workshop_.processBlock(preObrDryL_.data(), preObrDryR_.data(),
                                   p.workshopParams, p.roomProfile,
                                   shAmbPtrs_.data(), shDirPtrs_.data(),
                                   loDelL_.data(), loDelR_.data(),
                                   radar16, wsInfo, obrPool_,
                                   /*includeObrBassDelay=*/false,
                                   &p.workshopOrbAzOffsetDeg,
                                   &p.workshopOrbElOffsetDeg,
                                   &p.workshopOrbGainMul,
                                   detectedNativeSurround_ ? workInPtrs_.data() : nullptr,
                                   detectedNativeSurround_ ? nIn : 0,
                                   detectedIs51_,
                                   wsHtLfe_.data());
            dirtyWorkshop_ = true;
            if (workshopWakeupPendingReconcile_) {
                workshopWakeupPendingReconcile_ = false;
                lastRtWorkshopEpoch_ = workshopCompileEpoch_.load(std::memory_order_acquire);
                const int actualStft = wsInfo.activeStftLatency;
                if (actualStft != assumedWorkshopStft_) {
                    const int newWarm = computeWakeupWarmupSamples(
                        p, /*homeTheaterOut=*/true, /*workshopActive=*/true, /*useAdjustableRoom=*/false,
                        actualStft, /*obrPeak=*/0, /*activeLfDelay=*/0, /*workshopScriptChanged=*/true);
                    if (spatialState_ == SpatialBypassState::WarmingToActive) {
                        spatialWarmupRem_ = (actualStft > assumedWorkshopStft_)
                            ? std::max(spatialWarmupRem_, newWarm)
                            : std::min(spatialWarmupRem_, newWarm);
                    }
                    assumedWorkshopStft_ = actualStft;
                    spatialTotalDelay = actualStft;
                }
            }
            for (int q = 0; q < 16; ++q) {
                for (int i = 0; i < kBlockSize; ++i) shAmb_[q][i] += shDir_[q][i];
            }
            obrPool_.decode3OAToSpeakers(shAmbPtrs_.data(),
                                         wsInfo.useBassBypass ? loDelL_.data() : nullptr,
                                         wsInfo.useBassBypass ? loDelR_.data() : nullptr,
                                         outCh, nOut, kBlockSize, p.lfeTrimMinus10Db);
            if (!wsInfo.useBassBypass && detectedNativeSurround_ && nOut >= 4) {
                const float lfeTrim = p.lfeTrimMinus10Db ? 0.31622777f : 1.0f;
                for (int i = 0; i < kBlockSize; ++i) {
                    outCh[3][i] = wsHtLfe_[i] * lfeTrim;
                }
            }
            if (spatialState_ == SpatialBypassState::Active) {
                // Steady-state Active: exact original expression (0.000e+00 bit-exact parity!)
                for (int i = 0; i < kBlockSize; ++i) {
                    float transG = 1.0f;
                    if (transitionFadeSamples_ > 0) {
                        transG = 1.0f - static_cast<float>(transitionFadeSamples_) / static_cast<float>(transitionFadeTotal_);
                        --transitionFadeSamples_;
                    }
                    if (detectedNativeSurround_) {
                        for (int c = 0; c < nOut; ++c) {
                            const float dryC = (c < nIn) ? htDelayedDry_[c][i] : 0.0f;
                            const float wetC = outCh[c][i] * transG;
                            outCh[c][i] = (dryC + 1.0f * (wetC - dryC)) * userGain;
                        }
                    } else {
                        outCh[0][i] = (delayedDryL_[i] + 1.0f * (outCh[0][i] * transG - delayedDryL_[i])) * userGain;
                        outCh[1][i] = (delayedDryR_[i] + 1.0f * (outCh[1][i] * transG - delayedDryR_[i])) * userGain;
                        for (int c = 2; c < nOut; ++c) {
                            outCh[c][i] = (outCh[c][i] * transG) * userGain;
                        }
                    }
                }
            } else {
                const bool useEqualPower = (spatialTotalDelay > 0);
                const int dryChCount = detectedNativeSurround_ ? nIn : 2;
                for (int i = 0; i < kBlockSize; ++i) {
                    float transG = 1.0f;
                    if (spatialState_ != SpatialBypassState::WarmingToActive && transitionFadeSamples_ > 0) {
                        transG = 1.0f - static_cast<float>(transitionFadeSamples_) / static_cast<float>(transitionFadeTotal_);
                        --transitionFadeSamples_;
                    }
                    if (spatialState_ == SpatialBypassState::WarmingToActive) {
                        if (spatialWarmupRem_ > 0) {
                            --spatialWarmupRem_;
                            for (int c = 0; c < nOut; ++c) {
                                outCh[c][i] = (c < dryChCount) ? (workIn_[c][i] * userGain) : 0.0f;
                            }
                            continue;
                        }
                        spatialState_ = SpatialBypassState::FadingToActive;
                        transitionFadeSamples_ = 0;
                        transG = 1.0f;
                    }
                    if (spatialState_ == SpatialBypassState::FadingToActive) {
                        spatialWetMix_ = std::min(1.0f, spatialWetMix_ + mixStep);
                        if (spatialWetMix_ >= 1.0f) {
                            spatialWetMix_ = 1.0f;
                            spatialState_ = SpatialBypassState::Active;
                            if (detectedNativeSurround_) {
                                for (int c = 0; c < nOut; ++c) {
                                    const float dryC = (c < nIn) ? htDelayedDry_[c][i] : 0.0f;
                                    const float wetC = outCh[c][i] * transG;
                                    outCh[c][i] = (dryC + 1.0f * (wetC - dryC)) * userGain;
                                }
                            } else {
                                outCh[0][i] = (delayedDryL_[i] + 1.0f * (outCh[0][i] * transG - delayedDryL_[i])) * userGain;
                                outCh[1][i] = (delayedDryR_[i] + 1.0f * (outCh[1][i] * transG - delayedDryR_[i])) * userGain;
                                for (int c = 2; c < nOut; ++c) {
                                    outCh[c][i] = (outCh[c][i] * transG) * userGain;
                                }
                            }
                        } else {
                            const float gWet = useEqualPower ? std::sin(kHalfPi * spatialWetMix_) : spatialWetMix_;
                            const float gDry = useEqualPower ? std::cos(kHalfPi * spatialWetMix_) : (1.0f - spatialWetMix_);
                            for (int c = 0; c < nOut; ++c) {
                                const float dryDirect = (c < dryChCount) ? (workIn_[c][i] * userGain) : 0.0f;
                                const float wetC = outCh[c][i] * transG * userGain;
                                outCh[c][i] = gDry * dryDirect + gWet * wetC;
                            }
                        }
                    } else if (spatialState_ == SpatialBypassState::FadingToDirect) {
                        spatialWetMix_ = std::max(0.0f, spatialWetMix_ - mixStep);
                        if (spatialWetMix_ <= 0.0f) {
                            spatialWetMix_ = 0.0f;
                            for (int c = 0; c < nOut; ++c) {
                                outCh[c][i] = (c < dryChCount) ? (workIn_[c][i] * userGain) : 0.0f;
                            }
                        } else {
                            const float gWet = useEqualPower ? std::sin(kHalfPi * spatialWetMix_) : spatialWetMix_;
                            const float gDry = useEqualPower ? std::cos(kHalfPi * spatialWetMix_) : (1.0f - spatialWetMix_);
                            for (int c = 0; c < nOut; ++c) {
                                const float dryDirect = (c < dryChCount) ? (workIn_[c][i] * userGain) : 0.0f;
                                const float wetC = outCh[c][i] * transG * userGain;
                                outCh[c][i] = gDry * dryDirect + gWet * wetC;
                            }
                        }
                    } else {
                        if (detectedNativeSurround_) {
                            for (int c = 0; c < nOut; ++c) {
                                const float dryC = (c < nIn) ? htDelayedDry_[c][i] : 0.0f;
                                const float wetC = outCh[c][i] * transG;
                                outCh[c][i] = (dryC + 1.0f * (wetC - dryC)) * userGain;
                            }
                        } else {
                            outCh[0][i] = (delayedDryL_[i] + 1.0f * (outCh[0][i] * transG - delayedDryL_[i])) * userGain;
                            outCh[1][i] = (delayedDryR_[i] + 1.0f * (outCh[1][i] * transG - delayedDryR_[i])) * userGain;
                            for (int c = 2; c < nOut; ++c) {
                                outCh[c][i] = (outCh[c][i] * transG) * userGain;
                            }
                        }
                    }
                }
                if (spatialState_ == SpatialBypassState::FadingToDirect && spatialWetMix_ <= 0.0f) {
                    spatialState_ = SpatialBypassState::DirectSleep;
                }
                if (spatialState_ == SpatialBypassState::WarmingToActive) {
                    for (int s = 0; s < kRadarSectors; ++s) radar16[s] = 0.0f;
                }
            }
        } else if (detectedNativeSurround_) {
            // Native 5.1/7.1 pass-through directly to physical multi-channel speakers!
            for (int c = 0; c < nOut; ++c) {
                if (c < nIn) {
                    for (int i = 0; i < kBlockSize; ++i) outCh[c][i] = workIn_[c][i] * userGain;
                } else {
                    std::memset(outCh[c], 0, sizeof(float) * kBlockSize);
                }
            }
        } else {
            // Upmix stereo -> 3OA -> max-rE 5.1/7.1 speaker matrix (+ LR4 100 Hz -> LFE)
            const int lm = std::clamp(static_cast<int>(p.latencyMode), 0, 2);
            auto& upm = upmixers_[lm];
            const float* feedL = workIn_[0].data();
            const float* feedR = workIn_[1].data();
            const float* subL = nullptr;
            const float* subR = nullptr;
            if (p.bassBypassEnabled) {
                lr4_.setCutoff(p.bassBypassHz);
                lr4_.processSplit(workIn_[0].data(), workIn_[1].data(),
                                  hiL_.data(), hiR_.data(),
                                  loDelL_.data(), loDelR_.data(),
                                  kBlockSize, upm.latencySamples());
                dirtyLr4_ = true;
                feedL = hiL_.data();
                feedR = hiR_.data();
                subL = loDelL_.data();
                subR = loDelR_.data();
            }
            upm.process(feedL, feedR, shAmbPtrs_.data(), shDirPtrs_.data(), kBlockSize, p, radar16, /*applyObrEq=*/false);
            dirtyUpmixerMask_ |= static_cast<uint8_t>(1u << lm);
            // Recombine shAmb + shDir into shAmb for speaker decoding
            for (int q = 0; q < 16; ++q) {
                for (int i = 0; i < kBlockSize; ++i) shAmb_[q][i] += shDir_[q][i];
            }
            obrPool_.decode3OAToSpeakers(shAmbPtrs_.data(), subL, subR,
                                         outCh, nOut, kBlockSize, p.lfeTrimMinus10Db);

            if (spatialState_ == SpatialBypassState::Active) {
                // Steady-state Active: exact original expression (0.000e+00 bit-exact parity!)
                for (int i = 0; i < kBlockSize; ++i) {
                    outCh[0][i] = (delayedDryL_[i] + 1.0f * (outCh[0][i] - delayedDryL_[i])) * userGain;
                    outCh[1][i] = (delayedDryR_[i] + 1.0f * (outCh[1][i] - delayedDryR_[i])) * userGain;
                    for (int c = 2; c < nOut; ++c) {
                        outCh[c][i] *= userGain;
                    }
                }
            } else {
                const bool useEqualPower = (spatialTotalDelay > 0);
                for (int i = 0; i < kBlockSize; ++i) {
                    if (spatialState_ == SpatialBypassState::WarmingToActive) {
                        if (spatialWarmupRem_ > 0) {
                            --spatialWarmupRem_;
                            outCh[0][i] = workIn_[0][i] * userGain;
                            outCh[1][i] = workIn_[1][i] * userGain;
                            for (int c = 2; c < nOut; ++c) outCh[c][i] = 0.0f;
                            continue;
                        }
                        spatialState_ = SpatialBypassState::FadingToActive;
                        transitionFadeSamples_ = 0;
                    }
                    if (spatialState_ == SpatialBypassState::FadingToActive) {
                        spatialWetMix_ = std::min(1.0f, spatialWetMix_ + mixStep);
                        if (spatialWetMix_ >= 1.0f) {
                            spatialWetMix_ = 1.0f;
                            spatialState_ = SpatialBypassState::Active;
                            outCh[0][i] = (delayedDryL_[i] + 1.0f * (outCh[0][i] - delayedDryL_[i])) * userGain;
                            outCh[1][i] = (delayedDryR_[i] + 1.0f * (outCh[1][i] - delayedDryR_[i])) * userGain;
                            for (int c = 2; c < nOut; ++c) outCh[c][i] *= userGain;
                        } else {
                            const float gWet = useEqualPower ? std::sin(kHalfPi * spatialWetMix_) : spatialWetMix_;
                            const float gDry = useEqualPower ? std::cos(kHalfPi * spatialWetMix_) : (1.0f - spatialWetMix_);
                            outCh[0][i] = (gDry * workIn_[0][i] + gWet * outCh[0][i]) * userGain;
                            outCh[1][i] = (gDry * workIn_[1][i] + gWet * outCh[1][i]) * userGain;
                            for (int c = 2; c < nOut; ++c) outCh[c][i] *= (gWet * userGain);
                        }
                    } else if (spatialState_ == SpatialBypassState::FadingToDirect) {
                        spatialWetMix_ = std::max(0.0f, spatialWetMix_ - mixStep);
                        if (spatialWetMix_ <= 0.0f) {
                            spatialWetMix_ = 0.0f;
                            outCh[0][i] = workIn_[0][i] * userGain;
                            outCh[1][i] = workIn_[1][i] * userGain;
                            for (int c = 2; c < nOut; ++c) outCh[c][i] = 0.0f;
                        } else {
                            const float gWet = useEqualPower ? std::sin(kHalfPi * spatialWetMix_) : spatialWetMix_;
                            const float gDry = useEqualPower ? std::cos(kHalfPi * spatialWetMix_) : (1.0f - spatialWetMix_);
                            outCh[0][i] = (gDry * workIn_[0][i] + gWet * outCh[0][i]) * userGain;
                            outCh[1][i] = (gDry * workIn_[1][i] + gWet * outCh[1][i]) * userGain;
                            for (int c = 2; c < nOut; ++c) outCh[c][i] *= (gWet * userGain);
                        }
                    } else {
                        outCh[0][i] = (delayedDryL_[i] + 1.0f * (outCh[0][i] - delayedDryL_[i])) * userGain;
                        outCh[1][i] = (delayedDryR_[i] + 1.0f * (outCh[1][i] - delayedDryR_[i])) * userGain;
                        for (int c = 2; c < nOut; ++c) outCh[c][i] *= userGain;
                    }
                }
                if (spatialState_ == SpatialBypassState::FadingToDirect && spatialWetMix_ <= 0.0f) {
                    spatialState_ = SpatialBypassState::DirectSleep;
                }
                if (spatialState_ == SpatialBypassState::WarmingToActive) {
                    for (int s = 0; s < kRadarSectors; ++s) radar16[s] = 0.0f;
                }
            }
        }

        // Inject Home Theater radar speaker audition directly into physical speaker channel!
        if (audCh >= 0 && audCh < nOut) {
            double audSq = 0.0;
            for (int i = 0; i < kBlockSize; ++i) {
                outCh[audCh][i] += audBuf_[i];
                audSq += static_cast<double>(audBuf_[i]) * audBuf_[i];
            }
            const int sec = audRadarSector(audCh);
            radar16[sec] = std::max(radar16[sec], static_cast<float>(std::sqrt(audSq / kBlockSize)));
        }

        const bool spatialActiveForHpCal =
            p.spatialEnabled &&
            spatialState_ != SpatialBypassState::DirectSleep &&
            spatialState_ != SpatialBypassState::WarmingToActive;

        // Scene Flavor EQ (runs on ALL 6/8 physical speakers!) + Unified Headphone/Manual EQ + Single Post-EQ Preamp
        applyFlavorEq(outCh, nOut, p);
        applyUnifiedEq(outCh, nOut, p, /*homeTheaterOut=*/true, spatialActiveForHpCal);
        applyUnifiedPostEqPreamp(outCh, nOut, p, /*homeTheaterOut=*/true, HearingTestRouteState::None, spatialActiveForHpCal);

        // Hidden 2 ms True-Peak Safety Limiter across ALL 6/8 speaker channels!
        limiter_.process(outCh, nOut, kBlockSize, true, rawInPeak_.data());

        float pkOutL = 0.0f, pkOutR = 0.0f;
        double sqOut = 0.0;
        for (int i = 0; i < kBlockSize; ++i) {
            pkOutL = std::max(pkOutL, std::abs(outCh[0][i]));
            pkOutR = std::max(pkOutR, std::abs(outCh[1][i]));
            sqOut += 0.5 * (double(outCh[0][i]) * outCh[0][i] + double(outCh[1][i]) * outCh[1][i]);
        }
        outRmsAcc_ = 0.85f * outRmsAcc_ + 0.15f * static_cast<float>(sqOut / kBlockSize);
        meters_.inPeakL.store(pkInL, std::memory_order_relaxed);
        meters_.inPeakR.store(pkInR, std::memory_order_relaxed);
        meters_.outPeakL.store(pkOutL, std::memory_order_relaxed);
        meters_.outPeakR.store(pkOutR, std::memory_order_relaxed);
        meters_.inRmsDb.store(10.0f * std::log10(std::max(inRmsAcc_, 1e-10f)), std::memory_order_relaxed);
        meters_.outRmsDb.store(10.0f * std::log10(std::max(outRmsAcc_, 1e-10f)), std::memory_order_relaxed);
        meters_.limiterGrDb.store(limiter_.lastGainReductionDb(), std::memory_order_relaxed);
        meters_.personalPreampDb.store(0.0f, std::memory_order_relaxed);
        meters_.feedbackTripped.store(limiter_.isFeedbackTripped() ? 1 : 0, std::memory_order_relaxed);
        const int htReportedLat =
            (spatialState_ == SpatialBypassState::DirectSleep || spatialState_ == SpatialBypassState::WarmingToActive)
                ? limiter_.latencySamples()
                : (spatialTotalDelay + limiter_.latencySamples());
        meters_.algoLatencySamples.store(htReportedLat, std::memory_order_relaxed);
        rtAlgoLatencySamples_.store(htReportedLat, std::memory_order_relaxed);
        rtLatencyValid_.store(true, std::memory_order_release);
        for (int s = 0; s < kRadarSectors; ++s) {
            meters_.radarSector[s].store(radar16[s], std::memory_order_relaxed);
        }
        return;
    }

    // 4B. Spatializer -> OBR v2 3-Profile 3OA Pool (Headphones)
    float radar16[kRadarSectors] = {};
    float trimDb = p.userTrimDb + p.binauralLoudnessOffsetDb;
    const int rIdx = std::clamp(static_cast<int>(p.roomProfile), 0, 2);

    float* oL = outCh[0];
    float* oR = (nOut >= 2) ? outCh[1] : outCh[0];
    const float* levelerSideL = delayedDryL_.data();
    const float* levelerSideR = delayedDryR_.data();

    if (isDirectSleep) {
        const float userDryGain = std::pow(10.0f, p.userTrimDb / 20.0f);
        for (int i = 0; i < kBlockSize; ++i) {
            oL[i] = preObrDryL_[i] * userDryGain;
            if (nOut >= 2) {
                oR[i] = preObrDryR_[i] * userDryGain;
            }
        }
        for (int c = 2; c < nOut; ++c) {
            std::memset(outCh[c], 0, sizeof(float) * kBlockSize);
        }
        levelerSideL = preObrDryL_.data();
        levelerSideR = preObrDryR_.data();
    } else {
    const CustomSofa3OAMetrics c3oaMetrics = useCustom3OA ? customSofa3OA_.activeMetricsRt() : CustomSofa3OAMetrics{};
    if (workshopActive) {
        // Independent Spatial Workshop 3D Programmable Stage (2.0 Play-A + 5.1/7.1 Play-A/B; strictly bypassed when OFF!)
        WorkshopEngine::BlockOutputInfo wsInfo{};
        const float wsDirMatchOverride = useCustom3OA
            ? std::clamp(c3oaMetrics.frontalVocalGain / std::max(c3oaMetrics.directVocalGain, 1e-4f), 0.5f, 2.0f)
            : (useAdjustableRoom
                   ? std::clamp(adjMetrics.frontalVocalGain / std::max(adjMetrics.directVocalGain, 1e-4f), 0.5f, 2.0f)
                   : -1.0f);
        const int wsBassDelayOverride = useCustom3OA
            ? c3oaMetrics.lowFreqDelaySamples
            : (useAdjustableRoom ? adjMetrics.lowFreqDelaySamples : -1);
        workshop_.processBlock(preObrDryL_.data(), preObrDryR_.data(),
                               p.workshopParams, p.roomProfile,
                               shAmbPtrs_.data(), shDirPtrs_.data(),
                               loDelL_.data(), loDelR_.data(),
                               radar16, wsInfo, obrPool_,
                               /*includeObrBassDelay=*/true,
                               &p.workshopOrbAzOffsetDeg,
                               &p.workshopOrbElOffsetDeg,
                               &p.workshopOrbGainMul,
                               detectedNativeSurround_ ? workInPtrs_.data() : nullptr,
                               detectedNativeSurround_ ? nIn : 0,
                               detectedIs51_,
                               nullptr,
                               wsBassDelayOverride,
                               wsDirMatchOverride,
                               wsNearL_.data(),
                               wsNearR_.data(),
                               obrPeak);
        dirtyWorkshop_ = true;
        if (workshopWakeupPendingReconcile_) {
            workshopWakeupPendingReconcile_ = false;
            lastRtWorkshopEpoch_ = workshopCompileEpoch_.load(std::memory_order_acquire);
            const int actualStft = wsInfo.activeStftLatency;
            if (actualStft != assumedWorkshopStft_) {
                const int newWarm = computeWakeupWarmupSamples(
                    p, /*homeTheaterOut=*/false, /*workshopActive=*/true, useAdjustableRoom,
                    actualStft, obrPeak, activeLfDelay, /*workshopScriptChanged=*/true);
                if (spatialState_ == SpatialBypassState::WarmingToActive) {
                    spatialWarmupRem_ = (actualStft > assumedWorkshopStft_)
                        ? std::max(spatialWarmupRem_, newWarm)
                        : std::min(spatialWarmupRem_, newWarm);
                }
                assumedWorkshopStft_ = actualStft;
                spatialTotalDelay = actualStft + obrPeak;
            }
        }

        if (useCustom3OA) {
            const bool forceDir = (wsInfo.activeRoom == RoomProfile::Direct);
            bool wsHasDir = wsInfo.hasDirectSignal;
            if (audCh >= 0 && audCh < 8 && audCh != 3) {
                double audSq = 0.0;
                for (int i = 0; i < kBlockSize; ++i) audSq += static_cast<double>(audBuf_[i]) * audBuf_[i];
                radar16[audRadarSector(audCh)] = std::max(radar16[audRadarSector(audCh)],
                                                          static_cast<float>(std::sqrt(audSq / kBlockSize)));
                float shW[16] = {};
                WideStage3OAUpmixer::computeHorizontalSH3(audAzDeg(audCh) * (3.1415926535f / 180.0f), shW);
                if (!wsHasDir) {
                    for (int q = 0; q < 16; ++q) std::memset(shDir_[q].data(), 0, sizeof(float) * kBlockSize);
                }
                for (int q = 0; q < 16; ++q) {
                    const float w = shW[q];
                    for (int i = 0; i < kBlockSize; ++i) shDir_[q][i] += audBuf_[i] * w;
                }
                wsHasDir = true;
            }
            customSofa3OA_.processDual3OA(shAmbPtrs_.data(), shDirPtrs_.data(), wsHasDir,
                                          wetL_.data(), wetR_.data(), forceDir);
            dirtyCustom3OA_ = true;
            if (audCh == 3) {
                double audSq = 0.0;
                for (int i = 0; i < kBlockSize; ++i) {
                    wetL_[i] += audBuf_[i];
                    wetR_[i] += audBuf_[i];
                    audSq += static_cast<double>(audBuf_[i]) * audBuf_[i];
                }
                radar16[0] = std::max(radar16[0], static_cast<float>(std::sqrt(audSq / kBlockSize)));
            }
            if (wsInfo.useBassBypass) {
                constexpr float kSqrt2 = 1.41421356237309504880f;
                constexpr float kBassSideScale = 0.70f;
                const float gRoom = forceDir ? c3oaMetrics.directLowFreqGain : c3oaMetrics.frontalLowFreqGain;
                const float gMid  = kSqrt2 * gRoom;
                const float gSide = kSqrt2 * kBassSideScale * gRoom;
                for (int i = 0; i < kBlockSize; ++i) {
                    const float loL = loDelL_[i], loR = loDelR_[i];
                    const float m = 0.5f * (loL + loR);
                    const float s = 0.5f * (loL - loR);
                    wetL_[i] += gMid * m + gSide * s;
                    wetR_[i] += gMid * m - gSide * s;
                }
            }
            // Match Workshop room trim strictly to the actual active Custom3OA slot room (Red Team DSP-F8!)
            static constexpr float kWsRoomTrim[3] = { 0.00f, 0.02f, -2.08f };
            const RoomProfile effRoom = forceDir ? RoomProfile::Direct : c3oaMetrics.builtRoom;
            const float effTrimDb = kWsRoomTrim[std::clamp(static_cast<int>(effRoom), 0, 2)];
            const float wsTrimG = std::pow(10.0f, effTrimDb / 20.0f);
            for (int s = 0; s < kRadarSectors; ++s) radar16[s] *= wsTrimG;
            trimDb += effTrimDb;
        } else if (useAdjustableRoom && wsInfo.activeRoom != RoomProfile::Direct) {
            // Workshop using first-principles two-stage 3OA CinemaHall / ConcertHall (already BS.1770-locked to OBR Ambient = 0.00 dB!)
            adjustableRoom_.processDual3OA(shAmbPtrs_.data(), shDirPtrs_.data(), wsInfo.hasDirectSignal,
                                           wetL_.data(), wetR_.data());
            dirtyAdjustableRoom_ = true;
            if (wsInfo.useBassBypass) {
                constexpr float kSqrt2 = 1.41421356237309504880f;
                constexpr float kBassSideScale = 0.70f;
                const float gRoom = adjMetrics.frontalLowFreqGain;
                const float gMid  = kSqrt2 * gRoom;
                const float gSide = kSqrt2 * kBassSideScale * gRoom;
                for (int i = 0; i < kBlockSize; ++i) {
                    const float loL = loDelL_[i], loR = loDelR_[i];
                    const float m = 0.5f * (loL + loR);
                    const float s = 0.5f * (loL - loR);
                    wetL_[i] += gMid * m + gSide * s;
                    wetR_[i] += gMid * m - gSide * s;
                }
            }
        } else {
            if (wsInfo.activeRoom != lastWorkshopRoom_) {
                obrPool_.clearProfileState(wsInfo.activeRoom);
                if (spatialState_ == SpatialBypassState::Active ||
                    spatialState_ == SpatialBypassState::FadingToActive) {
                    transitionFadeSamples_ = transitionFadeTotal_;
                }
                lastWorkshopRoom_ = wsInfo.activeRoom;
            }

            if (wsInfo.activeRoom == RoomProfile::Direct) {
                for (int q = 0; q < 16; ++q) {
                    for (int i = 0; i < kBlockSize; ++i) shDir_[q][i] += shAmb_[q][i];
                }
                obrPool_.decode3OA(RoomProfile::Direct, shDirPtrs_.data(), wetL_.data(), wetR_.data(), false);
                dirtyObrMask_ |= static_cast<uint8_t>(1u << static_cast<int>(RoomProfile::Direct));
                directDrainBlocks_ = 0;
            } else {
                obrPool_.decode3OA(wsInfo.activeRoom, shAmbPtrs_.data(), wetL_.data(), wetR_.data(), false);
                dirtyObrMask_ |= static_cast<uint8_t>(1u << std::clamp(static_cast<int>(wsInfo.activeRoom), 0, 2));
                if (wsInfo.hasDirectSignal) directDrainBlocks_ = 20;
                if (directDrainBlocks_ > 0) {
                    obrPool_.decode3OA(RoomProfile::Direct, shDirPtrs_.data(), wetL_.data(), wetR_.data(), true);
                    dirtyObrMask_ |= static_cast<uint8_t>(1u << static_cast<int>(RoomProfile::Direct));
                    if (!wsInfo.hasDirectSignal && --directDrainBlocks_ == 0) {
                        obrPool_.clearProfileState(RoomProfile::Direct);
                    }
                }
            }

            if (wsInfo.useBassBypass) {
                constexpr float kSqrt2 = 1.41421356237309504880f;
                constexpr float kBassSideScale = 0.70f;
                const float gRoom = obrPool_.roomCal(wsInfo.activeRoom).frontalLowFreqGain;
                const float gMid  = kSqrt2 * gRoom;
                const float gSide = kSqrt2 * kBassSideScale * gRoom;
                for (int i = 0; i < kBlockSize; ++i) {
                    const float loL = loDelL_[i], loR = loDelR_[i];
                    const float m = 0.5f * (loL + loR);
                    const float s = 0.5f * (loL - loR);
                    wetL_[i] += gMid * m + gSide * s;
                    wetR_[i] += gMid * m - gSide * s;
                }
            }

            const float wsTrimG = std::pow(10.0f, wsInfo.roomTrimDb / 20.0f);
            for (int s = 0; s < kRadarSectors; ++s) radar16[s] *= wsTrimG;
            trimDb += wsInfo.roomTrimDb;
        }

        // Workshop-only Near-Field Ear-Proximity Bus (strictly inactive unless script uses `near > 0`)
        if (wsInfo.hasNearSignal) {
            for (int i = 0; i < kBlockSize; ++i) {
                wetL_[i] += wsNearL_[i];
                wetR_[i] += wsNearR_[i];
            }
        }
    } else if (useDiscretePinna) {
        // =========================================================================
        // v1.3 Discrete 14ch Pinna / BRIR Headphone Renderer (KEMAR / SADIE II / SONICOM / Custom WAV)
        // Red Team #1 [C4/C5/M1]: handles Native 5.1/7.1, 2.0 WideStage3OA/71OBR (via ITU 7.1 VBAP
        // with applyObrEq=false!), AND VirtualStereo20 cleanly with zero 3OA crosstalk!
        // =========================================================================
        for (int c = 0; c < 8; ++c) std::memset(earyWin8_[c].data(), 0, sizeof(float) * kBlockSize);
        float dryLfeBuf[kBlockSize] = {};
        bool addDryLfe = false;
        bool addStereoBass = false;

        if (detectedNativeSurround_) {
            const float targetSurGain = std::pow(10.0f, std::clamp(p.nativeSurroundTrimDb, -3.0f, 6.0f) / 20.0f);
            const float targetLfeGain = std::pow(10.0f, std::clamp(p.nativeLfeGainDb, -6.0f, 6.0f) / 20.0f);
            const float vocMix = std::clamp(p.vocalDirectMix, 0.0f, 1.0f);
            const float targetVocBoost = std::pow(10.0f, (vocMix * 3.5f) / 20.0f);
            const int lfeCompDelay = std::clamp(activeLfDelay - lfeLpfGdSamples_, 0, kLfeDelayMax - 1);
            const float lfePol = (activeLfGain < 0.0f) ? -1.0f : 1.0f;
            constexpr float kInvSqrt2 = 0.7071067811865475f;

            std::memcpy(earyWin8_[0].data(), workIn_[0].data(), sizeof(float) * kBlockSize);
            std::memcpy(earyWin8_[1].data(), workIn_[1].data(), sizeof(float) * kBlockSize);
            if (!nativeGainsInited_) {
                smoothSurroundGain_ = targetSurGain;
                smoothLfeGain_ = targetLfeGain;
                smoothNativeVocalBoost_ = targetVocBoost;
                nativeGainsInited_ = true;
            }
            for (int i = 0; i < kBlockSize; ++i) {
                smoothSurroundGain_ += paramSmoothAlpha_ * (targetSurGain - smoothSurroundGain_);
                smoothLfeGain_ += paramSmoothAlpha_ * (targetLfeGain - smoothLfeGain_);
                smoothNativeVocalBoost_ += paramSmoothAlpha_ * (targetVocBoost - smoothNativeVocalBoost_);

                earyWin8_[2][i] = workIn_[2][i] * smoothNativeVocalBoost_;
                if (p.nativeLfeDryBypass) {
                    const float lfeFilt = lfeLpf_.tick(workIn_[3][i]);
                    lfeDelayRing_[static_cast<size_t>(lfeDelayWrite_)] = lfeFilt;
                    int rPos = lfeDelayWrite_ - lfeCompDelay;
                    if (rPos < 0) rPos += kLfeDelayMax;
                    dryLfeBuf[i] = lfeDelayRing_[static_cast<size_t>(rPos)] * (kInvSqrt2 * smoothLfeGain_ * lfePol);
                    if (++lfeDelayWrite_ >= kLfeDelayMax) lfeDelayWrite_ = 0;
                    addDryLfe = true;
                    dirtyLfe_ = true;
                } else {
                    // No dedicated LFE HRIR in 14ch WAV -> fold symmetrically into FL/FR (Red Team #1 [C5])!
                    const float lfeFold = workIn_[3][i] * (0.5f * smoothLfeGain_);
                    earyWin8_[0][i] += lfeFold;
                    earyWin8_[1][i] += lfeFold;
                }
                if (detectedIs51_) {
                    // 5.1 ch4/ch5 -> SL/SR (±90 deg, NEVER split across SL+RL! Red Team #1 [M1])
                    earyWin8_[6][i] = workIn_[4][i] * smoothSurroundGain_;
                    earyWin8_[7][i] = workIn_[5][i] * smoothSurroundGain_;
                } else {
                    for (int c = 4; c < nIn; ++c) {
                        earyWin8_[c][i] = workIn_[c][i] * smoothSurroundGain_;
                    }
                }
            }
            auto chRms = [&](int c) -> float {
                double e = 0.0;
                for (int i = 0; i < kBlockSize; ++i) e += double(earyWin8_[c][i]) * earyWin8_[c][i];
                return static_cast<float>(std::sqrt(e / kBlockSize));
            };
            radar16[0] = chRms(2); radar16[3] = chRms(0); radar16[29] = chRms(1);
            radar16[8] = chRms(6); radar16[24] = chRms(7);
            if (!detectedIs51_) { radar16[12] = chRms(4); radar16[20] = chRms(5); }
        } else if (p.engineMode == EngineMode::VirtualStereo20) {
            std::memcpy(earyWin8_[0].data(), workIn_[0].data(), sizeof(float) * kBlockSize);
            std::memcpy(earyWin8_[1].data(), workIn_[1].data(), sizeof(float) * kBlockSize);
            radar16[3] = pkInL * 0.7f;
            radar16[29] = pkInR * 0.7f;
        } else {
            const int lm = std::clamp(static_cast<int>(p.latencyMode), 0, 2);
            auto& upm = upmixers_[lm];
            const float* feedL = workIn_[0].data();
            const float* feedR = workIn_[1].data();
            if (p.bassBypassEnabled) {
                lr4_.setCutoff(p.bassBypassHz);
                lr4_.processSplit(workIn_[0].data(), workIn_[1].data(),
                                  hiL_.data(), hiR_.data(),
                                  loDelL_.data(), loDelR_.data(),
                                  kBlockSize, upm.latencySamples() + activeLfDelay);
                dirtyLr4_ = true;
                feedL = hiL_.data();
                feedR = hiR_.data();
                addStereoBass = true;
            }
            // Essential: applyObrEq=false uses true ITU (30, 90, 135 deg) VBAP instead of KU100-3OA lifts!
            upm.processToWin71(feedL, feedR, earyWin8Ptrs_.data(), kBlockSize, p, radar16, /*applyObrEq=*/false);
            dirtyUpmixerMask_ |= static_cast<uint8_t>(1u << lm);
        }

        // Inject Radar Virtual Speaker audition into exact discrete 7.1 channel!
        if (audCh >= 0 && audCh < 8) {
            double audSq = 0.0;
            for (int i = 0; i < kBlockSize; ++i) {
                if (audCh == 3) {
                    dryLfeBuf[i] += audBuf_[i];
                    addDryLfe = true;
                } else {
                    earyWin8_[audCh][i] += audBuf_[i];
                }
                audSq += static_cast<double>(audBuf_[i]) * audBuf_[i];
            }
            const int sec = audRadarSector(audCh);
            radar16[sec] = std::max(radar16[sec], static_cast<float>(std::sqrt(audSq / kBlockSize)));
        }

        // Internal Discrete71Convolver speaker order: 0:FL, 1:FR, 2:C, 3:RL, 4:RR, 5:SL, 6:SR
        const float* spk7[Discrete71Convolver::kNumSpeakers] = {
            earyWin8_[0].data(), earyWin8_[1].data(), earyWin8_[2].data(),
            earyWin8_[4].data(), earyWin8_[5].data(), earyWin8_[6].data(), earyWin8_[7].data()
        };
        discreteConvolver_.processBlock(spk7, wetL_.data(), wetR_.data());
        dirtyDiscrete_ = true;

        if (addDryLfe) {
            for (int i = 0; i < kBlockSize; ++i) {
                wetL_[i] += dryLfeBuf[i];
                wetR_[i] += dryLfeBuf[i];
            }
        }
        if (addStereoBass) {
            constexpr float kSqrt2 = 1.41421356237309504880f;
            constexpr float kBassSideScale = 0.70f;
            const float gMid  = kSqrt2 * activeLfGain;
            const float gSide = kSqrt2 * kBassSideScale * activeLfGain;
            for (int i = 0; i < kBlockSize; ++i) {
                const float loL = loDelL_[i], loR = loDelR_[i];
                const float m = 0.5f * (loL + loR);
                const float s = 0.5f * (loL - loR);
                wetL_[i] += gMid * m + gSide * s;
                wetR_[i] += gMid * m - gSide * s;
            }
        }
        // Built-in & imported slots are already BS.1770 loudness-matched to OBR KU100 -> add exact native/music baseline trim
        trimDb += detectedNativeSurround_ ? nativeRoomCalDb_[rIdx] : modeTrimDb_[static_cast<int>(EngineMode::WideStage71OBR)][rIdx];
    } else if (detectedNativeSurround_) {
        // Native 5.1 / 7.1 game/movie headphone path (ZERO STFT upmix latency!)
        // Reuse pre-allocated earyWin8_ scratch (never used in native surround) for trimmed channel copies.
        const float targetSurGain = std::pow(10.0f, std::clamp(p.nativeSurroundTrimDb, -3.0f, 6.0f) / 20.0f);
        const float targetLfeGain = std::pow(10.0f, std::clamp(p.nativeLfeGainDb, -6.0f, 6.0f) / 20.0f);
        const float vocMix = std::clamp(p.vocalDirectMix, 0.0f, 1.0f);
        const float targetVocBoost = std::pow(10.0f, (vocMix * 3.5f) / 20.0f);
        const bool splitDirectCenter = (p.roomProfile != RoomProfile::Direct && vocMix > 1e-4f);

        std::memcpy(earyWin8_[0].data(), workIn_[0].data(), sizeof(float) * kBlockSize);
        std::memcpy(earyWin8_[1].data(), workIn_[1].data(), sizeof(float) * kBlockSize);
        for (int c = 2; c < 8; ++c) {
            std::memset(earyWin8_[c].data(), 0, sizeof(float) * kBlockSize);
        }

        // Compute pre-split Center RMS for accurate radar metering
        const int effNatRIdx = useAdjustableRoom ? static_cast<int>(RoomProfile::Ambient) : rIdx;
        double centerSq = 0.0;
        const float dirCenterCal = splitDirectCenter
            ? (useAdjustableRoom
                   ? std::clamp(adjMetrics.frontalVocalGain / std::max(adjMetrics.directVocalGain, 1e-4f), 0.5f, 2.0f)
                   : std::pow(10.0f, (nativeRoomCalDb_[static_cast<int>(RoomProfile::Direct)] - nativeRoomCalDb_[rIdx]) / 20.0f))
            : 1.0f;
        if (splitDirectCenter) {
            for (int q = 0; q < 16; ++q) std::memset(shDir_[q].data(), 0, sizeof(float) * kBlockSize);
        }

        const int lfeCompDelay = std::clamp(activeLfDelay - lfeLpfGdSamples_, 0, kLfeDelayMax - 1);
        const float roomCalInv = std::pow(10.0f, -nativeRoomCalDb_[effNatRIdx] / 20.0f);
        constexpr float kInvSqrt2 = 0.7071067811865475f;

        // Per-sample 10 ms smoothed surround trim, center dialogue clarity, and LFE gain (zero zipper noise!)
        if (!nativeGainsInited_) {
            smoothSurroundGain_ = targetSurGain;
            smoothLfeGain_ = targetLfeGain;
            smoothNativeVocalBoost_ = targetVocBoost;
            nativeGainsInited_ = true;
        }
        float dryLfeBuf[kBlockSize];
        for (int i = 0; i < kBlockSize; ++i) {
            smoothSurroundGain_ += paramSmoothAlpha_ * (targetSurGain - smoothSurroundGain_);
            smoothLfeGain_ += paramSmoothAlpha_ * (targetLfeGain - smoothLfeGain_);
            smoothNativeVocalBoost_ += paramSmoothAlpha_ * (targetVocBoost - smoothNativeVocalBoost_);

            const float cBoosted = workIn_[2][i] * smoothNativeVocalBoost_;
            centerSq += static_cast<double>(cBoosted) * cBoosted;
            if (splitDirectCenter) {
                earyWin8_[2][i] = cBoosted * (1.0f - vocMix);
                const float cDir = cBoosted * vocMix * dirCenterCal;
                for (int q = 0; q < 16; ++q) {
                    if (std::abs(nativeCenterSH_[q]) > 1e-7f) {
                        shDir_[q][i] = cDir * nativeCenterSH_[q];
                    }
                }
            } else {
                earyWin8_[2][i] = cBoosted;
            }

            if (p.nativeLfeDryBypass) {
                const float lfeFilt = lfeLpf_.tick(workIn_[3][i]);
                lfeDelayRing_[static_cast<size_t>(lfeDelayWrite_)] = lfeFilt;
                int rPos = lfeDelayWrite_ - lfeCompDelay;
                if (rPos < 0) rPos += kLfeDelayMax;
                dryLfeBuf[i] = lfeDelayRing_[static_cast<size_t>(rPos)] * (kInvSqrt2 * smoothLfeGain_ * roomCalInv);
                if (++lfeDelayWrite_ >= kLfeDelayMax) lfeDelayWrite_ = 0;
                dirtyLfe_ = true;
            } else {
                earyWin8_[3][i] = workIn_[3][i] * smoothLfeGain_;
                dryLfeBuf[i] = 0.0f;
            }

            for (int c = 4; c < nIn; ++c) {
                earyWin8_[c][i] = workIn_[c][i] * smoothSurroundGain_;
            }
        }

        obrPool_.encodeWindowsSurroundTo3OA(earyWin8Ptrs_.data(), nIn, detectedIs51_,
                                            shAmbPtrs_.data(), kBlockSize, p.nativeLfeDryBypass);
        if (useAdjustableRoom) {
            if (audCh >= 0 && audCh < 8) {
                double audSq = 0.0;
                for (int i = 0; i < kBlockSize; ++i) audSq += static_cast<double>(audBuf_[i]) * audBuf_[i];
                radar16[audRadarSector(audCh)] = std::max(radar16[audRadarSector(audCh)],
                                                          static_cast<float>(std::sqrt(audSq / kBlockSize)));
                if (audCh != 3) {
                    float shW[16] = {};
                    WideStage3OAUpmixer::computeHorizontalSH3(audAzDeg(audCh) * (3.1415926535f / 180.0f), shW);
                    for (int q = 0; q < 16; ++q) {
                        const float w = shW[q];
                        for (int i = 0; i < kBlockSize; ++i) shAmb_[q][i] += audBuf_[i] * w;
                    }
                }
            }
            adjustableRoom_.processDual3OA(shAmbPtrs_.data(), shDirPtrs_.data(), splitDirectCenter,
                                           wetL_.data(), wetR_.data());
            dirtyAdjustableRoom_ = true;
            if (audCh == 3) {
                for (int i = 0; i < kBlockSize; ++i) { wetL_[i] += audBuf_[i]; wetR_[i] += audBuf_[i]; }
            }
        } else {
            obrPool_.decode3OA(p.roomProfile, shAmbPtrs_.data(), wetL_.data(), wetR_.data(), false);
            dirtyObrMask_ |= static_cast<uint8_t>(1u << rIdx);

            if (splitDirectCenter) {
                nativeDirectDrainBlocks_ = 3;
                obrPool_.decode3OA(RoomProfile::Direct, shDirPtrs_.data(), wetL_.data(), wetR_.data(), true);
                dirtyObrMask_ |= static_cast<uint8_t>(1u << static_cast<int>(RoomProfile::Direct));
            } else if (nativeDirectDrainBlocks_ > 0) {
                for (int q = 0; q < 16; ++q) std::memset(shDir_[q].data(), 0, sizeof(float) * kBlockSize);
                obrPool_.decode3OA(RoomProfile::Direct, shDirPtrs_.data(), wetL_.data(), wetR_.data(), true);
                dirtyObrMask_ |= static_cast<uint8_t>(1u << static_cast<int>(RoomProfile::Direct));
                if (--nativeDirectDrainBlocks_ == 0) {
                    obrPool_.clearProfileState(RoomProfile::Direct);
                }
            }
        }

        if (p.nativeLfeDryBypass) {
            for (int i = 0; i < kBlockSize; ++i) {
                wetL_[i] += dryLfeBuf[i];
                wetR_[i] += dryLfeBuf[i];
            }
        }
        trimDb += nativeRoomCalDb_[effNatRIdx];

        // Light up radar sectors for post-trim native 5.1/7.1 channels
        auto chRms = [&](int c) -> float {
            double e = 0.0;
            for (int i = 0; i < kBlockSize; ++i) e += double(earyWin8_[c][i]) * earyWin8_[c][i];
            return static_cast<float>(std::sqrt(e / kBlockSize));
        };
        radar16[0]  = static_cast<float>(std::sqrt(centerSq / kBlockSize)); // C (0°)
        radar16[3]  = chRms(0); // FL (+30° ≈ +33.75°)
        radar16[29] = chRms(1); // FR (-30° ≈ -33.75°)
        radar16[8]  = chRms(detectedIs51_ ? 4 : 6); // SL (+90°)
        radar16[24] = chRms(detectedIs51_ ? 5 : 7); // SR (-90°)
        if (!detectedIs51_) {
            radar16[12] = chRms(4); // RL (+135°)
            radar16[20] = chRms(5); // RR (-135°)
        }
    } else if (p.engineMode == EngineMode::VirtualStereo20) {
        const int effRIdx = useAdjustableRoom ? static_cast<int>(RoomProfile::Ambient) : rIdx;
        obrPool_.encodeStereoTo3OA(workIn_[0].data(), workIn_[1].data(),
                                   shAmbPtrs_.data(), kBlockSize, false);
        if (useAdjustableRoom) {
            if (audCh >= 0 && audCh < 8) {
                double audSq = 0.0;
                for (int i = 0; i < kBlockSize; ++i) audSq += static_cast<double>(audBuf_[i]) * audBuf_[i];
                radar16[audRadarSector(audCh)] = std::max(radar16[audRadarSector(audCh)],
                                                          static_cast<float>(std::sqrt(audSq / kBlockSize)));
                if (audCh != 3) {
                    float shW[16] = {};
                    WideStage3OAUpmixer::computeHorizontalSH3(audAzDeg(audCh) * (3.1415926535f / 180.0f), shW);
                    for (int q = 0; q < 16; ++q) {
                        const float w = shW[q];
                        for (int i = 0; i < kBlockSize; ++i) shAmb_[q][i] += audBuf_[i] * w;
                    }
                }
            }
            adjustableRoom_.processDual3OA(shAmbPtrs_.data(), nullptr, false, wetL_.data(), wetR_.data());
            dirtyAdjustableRoom_ = true;
            if (audCh == 3) {
                for (int i = 0; i < kBlockSize; ++i) { wetL_[i] += audBuf_[i]; wetR_[i] += audBuf_[i]; }
            }
        } else {
            obrPool_.decode3OA(p.roomProfile, shAmbPtrs_.data(), wetL_.data(), wetR_.data(), false);
            dirtyObrMask_ |= static_cast<uint8_t>(1u << rIdx);
        }
        trimDb += modeTrimDb_[static_cast<int>(EngineMode::VirtualStereo20)][effRIdx];
        radar16[3]  = pkInL * 0.7f;
        radar16[29] = pkInR * 0.7f;
    }
#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
    else if (p.engineMode == EngineMode::EaryRef) {
        const int effRIdx = useAdjustableRoom ? static_cast<int>(RoomProfile::Ambient) : rIdx;
        const float stretchNorm = std::clamp((p.stretchMaxDeg - 30.0f) / 105.0f, 0.0f, 1.0f);
        earyRef_.process(workIn_[0].data(), workIn_[1].data(),
                         earyWin8Ptrs_.data(), kBlockSize,
                         stretchNorm, p.earyLeakCenter,
                         p.earyCrosstalk, p.earyRearBias,
                         p.earyLfeCutoffHz, p.earyLfeLevelDb);
        dirtyEary_ = true;
        obrPool_.encodeWindowsSurroundTo3OA(earyWin8Ptrs_.data(), 8, false,
                                            shAmbPtrs_.data(), kBlockSize);
        if (useAdjustableRoom) {
            if (audCh >= 0 && audCh < 8 && audCh != 3) {
                float shW[16] = {};
                WideStage3OAUpmixer::computeHorizontalSH3(audAzDeg(audCh) * (3.1415926535f / 180.0f), shW);
                for (int q = 0; q < 16; ++q) {
                    const float w = shW[q];
                    for (int i = 0; i < kBlockSize; ++i) shAmb_[q][i] += audBuf_[i] * w;
                }
            }
            adjustableRoom_.processDual3OA(shAmbPtrs_.data(), nullptr, false, wetL_.data(), wetR_.data());
            dirtyAdjustableRoom_ = true;
            if (audCh == 3) {
                for (int i = 0; i < kBlockSize; ++i) { wetL_[i] += audBuf_[i]; wetR_[i] += audBuf_[i]; }
            }
        } else {
            obrPool_.decode3OA(p.roomProfile, shAmbPtrs_.data(), wetL_.data(), wetR_.data(), false);
            dirtyObrMask_ |= static_cast<uint8_t>(1u << rIdx);
        }
        trimDb += modeTrimDb_[static_cast<int>(EngineMode::EaryRef)][effRIdx];
        const float earyTrimG = std::pow(10.0f, modeTrimDb_[static_cast<int>(EngineMode::EaryRef)][effRIdx] / 20.0f);
        auto eRms = [&](int c) -> float {
            double e = 0.0;
            for (int i = 0; i < kBlockSize; ++i) e += double(earyWin8_[c][i]) * earyWin8_[c][i];
            return static_cast<float>(std::sqrt(e / kBlockSize)) * earyTrimG;
        };
        radar16[0] = eRms(2); radar16[3] = eRms(0); radar16[29] = eRms(1);
        radar16[8] = eRms(6); radar16[24] = eRms(7); radar16[12] = eRms(4); radar16[20] = eRms(5);
    }
#endif
    else if (p.engineMode == EngineMode::WideStage71OBR) {
        // Discrete 7.1 Virtual Speakers (ERB-PCA VBAP + Phase-Intact Surround) -> OBR ITU 7.1 Binaural!
        const int effRIdx = useAdjustableRoom ? static_cast<int>(RoomProfile::Ambient) : rIdx;
        const int lm = std::clamp(static_cast<int>(p.latencyMode), 0, 2);
        auto& upm = upmixers_[lm];

        const float* feedL = workIn_[0].data();
        const float* feedR = workIn_[1].data();
        if (p.bassBypassEnabled) {
            lr4_.setCutoff(p.bassBypassHz);
            lr4_.processSplit(workIn_[0].data(), workIn_[1].data(),
                              hiL_.data(), hiR_.data(),
                              loDelL_.data(), loDelR_.data(),
                              kBlockSize, upm.latencySamples() + activeLfDelay);
            dirtyLr4_ = true;
            feedL = hiL_.data();
            feedR = hiR_.data();
        }

        upm.processToWin71(feedL, feedR, earyWin8Ptrs_.data(), kBlockSize, p, radar16);
        dirtyUpmixerMask_ |= static_cast<uint8_t>(1u << lm);

        obrPool_.encodeWindowsSurroundTo3OA(earyWin8Ptrs_.data(), 8, false,
                                            shAmbPtrs_.data(), kBlockSize);
        if (useAdjustableRoom) {
            if (audCh >= 0 && audCh < 8) {
                double audSq = 0.0;
                for (int i = 0; i < kBlockSize; ++i) audSq += static_cast<double>(audBuf_[i]) * audBuf_[i];
                radar16[audRadarSector(audCh)] = std::max(radar16[audRadarSector(audCh)],
                                                          static_cast<float>(std::sqrt(audSq / kBlockSize)));
                if (audCh != 3) {
                    float shW[16] = {};
                    WideStage3OAUpmixer::computeHorizontalSH3(audAzDeg(audCh) * (3.1415926535f / 180.0f), shW);
                    for (int q = 0; q < 16; ++q) {
                        const float w = shW[q];
                        for (int i = 0; i < kBlockSize; ++i) shAmb_[q][i] += audBuf_[i] * w;
                    }
                }
            }
            adjustableRoom_.processDual3OA(shAmbPtrs_.data(), nullptr, false, wetL_.data(), wetR_.data());
            dirtyAdjustableRoom_ = true;
            if (audCh == 3) {
                for (int i = 0; i < kBlockSize; ++i) { wetL_[i] += audBuf_[i]; wetR_[i] += audBuf_[i]; }
            }
        } else {
            obrPool_.decode3OA(p.roomProfile, shAmbPtrs_.data(), wetL_.data(), wetR_.data(), false);
            dirtyObrMask_ |= static_cast<uint8_t>(1u << rIdx);
        }

        if (p.bassBypassEnabled) {
            // FP11.4 Phase C: Phase-aligned <80 Hz stereo headphone bypass with c=0.15 gentle crossfeed guard
            // (Red-Team C2-M1: 71OBR does NOT split vocalDirectMix/diffuseAmbientSend -> locked strictly to gRoom!).
            constexpr float kSqrt2 = 1.41421356237309504880f;
            constexpr float kBassSideScale = 0.70f; // 1 - 2*c for c = 0.15 (DC Hard-L ILD = +15.1 dB, zero dead ear)
            const float gRoom = useAdjustableRoom ? adjMetrics.frontalLowFreqGain : obrPool_.roomCal(p.roomProfile).frontalLowFreqGain;
            const float gMid  = kSqrt2 * gRoom;
            const float gSide = kSqrt2 * kBassSideScale * gRoom;
            double eL = 0.0, eR = 0.0, eLR = 0.0;
            for (int i = 0; i < kBlockSize; ++i) {
                const float loL = loDelL_[i], loR = loDelR_[i];
                eL  += double(loL) * loL;
                eR  += double(loR) * loR;
                eLR += double(loL) * loR;
                const float m = 0.5f * (loL + loR);
                const float s = 0.5f * (loL - loR);
                wetL_[i] += gMid * m + gSide * s;
                wetR_[i] += gMid * m - gSide * s;
            }
            const double invN = 1.0 / static_cast<double>(kBlockSize);
            eL *= invN; eR *= invN; eLR *= invN;
            const double pC  = std::clamp(eLR, 0.0, std::min(eL, eR));
            const float subC = static_cast<float>(std::sqrt(std::max(0.0, 2.0 * pC)));
            const float subL = static_cast<float>(std::sqrt(std::max(0.0, eL - pC)));
            const float subR = static_cast<float>(std::sqrt(std::max(0.0, eR - pC)));
            radar16[0]  = std::hypot(radar16[0],  subC);
            radar16[3]  = std::hypot(radar16[3],  subL);
            radar16[29] = std::hypot(radar16[29], subR);
        }

        const float ws71TrimG = std::pow(10.0f, modeTrimDb_[static_cast<int>(EngineMode::WideStage71OBR)][effRIdx] / 20.0f);
        for (int s = 0; s < kRadarSectors; ++s) radar16[s] *= ws71TrimG;
        trimDb += modeTrimDb_[static_cast<int>(EngineMode::WideStage71OBR)][effRIdx];
    }
    else {
        // Primary Engine: WideStage3OA (FP11.4 Constant-Power Arc + SN3D Norm + Phase-Aligned Stereo <80 Hz)
        const int effRIdx = useAdjustableRoom ? static_cast<int>(RoomProfile::Ambient) : rIdx;
        const int lm = std::clamp(static_cast<int>(p.latencyMode), 0, 2);
        auto& upm = upmixers_[lm];

        const float* feedL = workIn_[0].data();
        const float* feedR = workIn_[1].data();
        if (p.bassBypassEnabled) {
            lr4_.setCutoff(p.bassBypassHz);
            lr4_.processSplit(workIn_[0].data(), workIn_[1].data(),
                              hiL_.data(), hiR_.data(),
                              loDelL_.data(), loDelR_.data(),
                              kBlockSize, upm.latencySamples() + activeLfDelay);
            dirtyLr4_ = true;
            feedL = hiL_.data();
            feedR = hiR_.data();
        }

        const float gRoom = useCustom3OA ? c3oaMetrics.frontalLowFreqGain
            : (useAdjustableRoom ? adjMetrics.frontalLowFreqGain : obrPool_.roomCal(p.roomProfile).frontalLowFreqGain);
        const float gDir  = useCustom3OA ? c3oaMetrics.directLowFreqGain
            : (useAdjustableRoom ? adjMetrics.directLowFreqGain  : obrPool_.roomCal(RoomProfile::Direct).frontalLowFreqGain);
        const float vRoom = useCustom3OA ? c3oaMetrics.frontalVocalGain
            : (useAdjustableRoom ? adjMetrics.frontalVocalGain   : obrPool_.roomCal(p.roomProfile).frontalVocalGain);
        const float vDir  = useCustom3OA ? c3oaMetrics.directVocalGain
            : (useAdjustableRoom ? adjMetrics.directVocalGain    : obrPool_.roomCal(RoomProfile::Direct).frontalVocalGain);
        const bool splitRoom = (p.roomProfile != RoomProfile::Direct);
        const float dirLowCal = splitRoom
            ? std::clamp(std::abs(gRoom) / std::max(std::abs(gDir), 1e-4f), 0.5f, 2.0f)
            : 1.0f;
        const float dirVocalExtra = splitRoom
            ? std::clamp((vRoom / std::max(vDir, 1e-4f)) / dirLowCal, 0.5f, 2.0f)
            : 1.0f;

        upm.process(feedL, feedR, shAmbPtrs_.data(), shDirPtrs_.data(),
                    kBlockSize, p, radar16, /*applyObrEq=*/true, dirLowCal, dirVocalExtra);
        dirtyUpmixerMask_ |= static_cast<uint8_t>(1u << lm);

        if (useCustom3OA) {
            bool wantDir = (p.roomProfile == RoomProfile::Direct) ||
                           (p.vocalDirectMix > 1e-4f) || (p.diffuseAmbientSend < 0.999f);
            if (audCh >= 0 && audCh < 8 && audCh != 3) {
                double audSq = 0.0;
                for (int i = 0; i < kBlockSize; ++i) audSq += static_cast<double>(audBuf_[i]) * audBuf_[i];
                radar16[audRadarSector(audCh)] = std::max(radar16[audRadarSector(audCh)],
                                                          static_cast<float>(std::sqrt(audSq / kBlockSize)));
                float shW[16] = {};
                WideStage3OAUpmixer::computeHorizontalSH3(audAzDeg(audCh) * (3.1415926535f / 180.0f), shW);
                if (!wantDir) {
                    for (int q = 0; q < 16; ++q) std::memset(shDir_[q].data(), 0, sizeof(float) * kBlockSize);
                }
                for (int q = 0; q < 16; ++q) {
                    const float w = shW[q];
                    for (int i = 0; i < kBlockSize; ++i) shDir_[q][i] += audBuf_[i] * w;
                }
                wantDir = true;
            }
            customSofa3OA_.processDual3OA(shAmbPtrs_.data(), shDirPtrs_.data(), wantDir,
                                          wetL_.data(), wetR_.data(), /*forceDirectRoom=*/false);
            dirtyCustom3OA_ = true;
            if (audCh == 3) {
                double audSq = 0.0;
                for (int i = 0; i < kBlockSize; ++i) {
                    wetL_[i] += audBuf_[i];
                    wetR_[i] += audBuf_[i];
                    audSq += static_cast<double>(audBuf_[i]) * audBuf_[i];
                }
                radar16[0] = std::max(radar16[0], static_cast<float>(std::sqrt(audSq / kBlockSize)));
            }
        } else if (useAdjustableRoom) {
            const bool wantDir = (p.vocalDirectMix > 1e-4f || p.diffuseAmbientSend < 0.999f);
            if (audCh >= 0 && audCh < 8) {
                double audSq = 0.0;
                for (int i = 0; i < kBlockSize; ++i) audSq += static_cast<double>(audBuf_[i]) * audBuf_[i];
                radar16[audRadarSector(audCh)] = std::max(radar16[audRadarSector(audCh)],
                                                          static_cast<float>(std::sqrt(audSq / kBlockSize)));
                if (audCh != 3) {
                    float shW[16] = {};
                    WideStage3OAUpmixer::computeHorizontalSH3(audAzDeg(audCh) * (3.1415926535f / 180.0f), shW);
                    for (int q = 0; q < 16; ++q) {
                        const float w = shW[q];
                        for (int i = 0; i < kBlockSize; ++i) shAmb_[q][i] += audBuf_[i] * w;
                    }
                }
            }
            adjustableRoom_.processDual3OA(shAmbPtrs_.data(), shDirPtrs_.data(), wantDir,
                                           wetL_.data(), wetR_.data());
            dirtyAdjustableRoom_ = true;
            if (audCh == 3) {
                for (int i = 0; i < kBlockSize; ++i) { wetL_[i] += audBuf_[i]; wetR_[i] += audBuf_[i]; }
            }
            directDrainBlocks_ = 0;
        } else if (p.roomProfile == RoomProfile::Direct) {
            // Single Direct decode pass (sum both SH beds into shDir_)
            for (int q = 0; q < 16; ++q) {
                for (int i = 0; i < kBlockSize; ++i) shDir_[q][i] += shAmb_[q][i];
            }
            obrPool_.decode3OA(RoomProfile::Direct, shDirPtrs_.data(), wetL_.data(), wetR_.data(), false);
            dirtyObrMask_ |= static_cast<uint8_t>(1u << static_cast<int>(RoomProfile::Direct));
            directDrainBlocks_ = 0;
        } else {
            // Unified active room decode + optional Direct vocal clarity / hall trim with full >5*tau tail drain
            obrPool_.decode3OA(p.roomProfile, shAmbPtrs_.data(), wetL_.data(), wetR_.data(), false);
            dirtyObrMask_ |= static_cast<uint8_t>(1u << rIdx);
            const bool wantDirect = (p.vocalDirectMix > 1e-4f || p.diffuseAmbientSend < 0.999f);
            if (wantDirect) directDrainBlocks_ = 20;
            if (directDrainBlocks_ > 0) {
                obrPool_.decode3OA(RoomProfile::Direct, shDirPtrs_.data(), wetL_.data(), wetR_.data(), true);
                dirtyObrMask_ |= static_cast<uint8_t>(1u << static_cast<int>(RoomProfile::Direct));
                if (!wantDirect && --directDrainBlocks_ == 0) {
                    obrPool_.clearProfileState(RoomProfile::Direct);
                }
            }
        }

        if (p.bassBypassEnabled) {
            // FP11.4 Phase C: Phase-aligned <80 Hz stereo headphone bypass with exact M/S room-split matching
            // (Red-Team C2-M2: matches both vocalDirectMix on Mid & diffuseAmbientSend on Side, 10 ms smoothed!)
            // + c = 0.15 gentle crossfeed guard (1 - 2c = 0.70, eliminates dead-ear hard-L tear).
            constexpr float kSqrt2 = 1.41421356237309504880f;
            constexpr float kBassSideScale = 0.70f;
            const float vocMix   = splitRoom ? std::clamp(p.vocalDirectMix, 0.0f, 1.0f) : 0.0f;
            const float diffAmb  = splitRoom ? std::clamp(p.diffuseAmbientSend, 0.0f, 1.0f) : 1.0f;
            const float tgtGMid  = kSqrt2 * ((1.0f - vocMix) * gRoom + vocMix * gDir * dirLowCal);
            const float tgtGSide = kSqrt2 * kBassSideScale * (diffAmb * gRoom + (1.0f - diffAmb) * gDir);
            if (!bassGainInited_) {
                smoothBassMidG_  = tgtGMid;
                smoothBassSideG_ = tgtGSide;
                bassGainInited_  = true;
            }
            const float a = paramSmoothAlpha_;
            double eL = 0.0, eR = 0.0, eLR = 0.0;
            for (int i = 0; i < kBlockSize; ++i) {
                smoothBassMidG_  += a * (tgtGMid  - smoothBassMidG_);
                smoothBassSideG_ += a * (tgtGSide - smoothBassSideG_);
                const float loL = loDelL_[i], loR = loDelR_[i];
                eL  += double(loL) * loL;
                eR  += double(loR) * loR;
                eLR += double(loL) * loR;
                const float m = 0.5f * (loL + loR);
                const float s = 0.5f * (loL - loR);
                wetL_[i] += smoothBassMidG_ * m + smoothBassSideG_ * s;
                wetR_[i] += smoothBassMidG_ * m - smoothBassSideG_ * s;
            }
            // MVDR stereo sub-bass radar fusion (zero bleed into sector 5 for Test 8b!)
            const double invN = 1.0 / static_cast<double>(kBlockSize);
            eL *= invN; eR *= invN; eLR *= invN;
            const double pC  = std::clamp(eLR, 0.0, std::min(eL, eR));
            const float subC = static_cast<float>(std::sqrt(std::max(0.0, 2.0 * pC)));
            const float subL = static_cast<float>(std::sqrt(std::max(0.0, eL - pC)));
            const float subR = static_cast<float>(std::sqrt(std::max(0.0, eR - pC)));
            radar16[0]  = std::hypot(radar16[0],  subC);
            radar16[1]  = std::hypot(radar16[1],  subC * 0.7f);
            radar16[31] = std::hypot(radar16[31], subC * 0.7f);
            radar16[3]  = std::hypot(radar16[3],  subL);
            radar16[29] = std::hypot(radar16[29], subR);
        }

        const float ws3TrimG = std::pow(10.0f, modeTrimDb_[static_cast<int>(EngineMode::WideStage3OA)][effRIdx] / 20.0f);
        for (int s = 0; s < kRadarSectors; ++s) radar16[s] *= ws3TrimG;
        trimDb += modeTrimDb_[static_cast<int>(EngineMode::WideStage3OA)][effRIdx];
    }

    // Inject Radar Virtual Speaker Audition into OBR 3OA path (ONLY when native OBRDefault is active!)
    if (!useDiscretePinna && !useCustom3OA && !useAdjustableRoom && audCh >= 0 && audCh < 8) {
        double audSq = 0.0;
        for (int i = 0; i < kBlockSize; ++i) audSq += static_cast<double>(audBuf_[i]) * audBuf_[i];
        const int sec = audRadarSector(audCh);
        radar16[sec] = std::max(radar16[sec], static_cast<float>(std::sqrt(audSq / kBlockSize)));
        if (audCh == 3) {
            for (int i = 0; i < kBlockSize; ++i) { wetL_[i] += audBuf_[i]; wetR_[i] += audBuf_[i]; }
        } else {
            float shW[16] = {};
            WideStage3OAUpmixer::computeHorizontalSH3(audAzDeg(audCh) * (3.1415926535f / 180.0f), shW);
            for (int q = 0; q < 16; ++q) {
                const float w = shW[q];
                for (int i = 0; i < kBlockSize; ++i) shDir_[q][i] = audBuf_[i] * w;
            }
            obrPool_.decode3OA(p.roomProfile, shDirPtrs_.data(), wetL_.data(), wetR_.data(), /*accumulate=*/true);
            dirtyObrMask_ |= static_cast<uint8_t>(1u << rIdx);
        }
    }

    // Apply calibrated mode gain + clickless 10 ms transition fade + 5-state Win+Alt+V low-latency crossfade
    const float modeGain = std::pow(10.0f, trimDb / 20.0f);
    const float userDryGain = std::pow(10.0f, p.userTrimDb / 20.0f);
    const float mixStep = 1.0f / static_cast<float>(transitionFadeTotal_);
    constexpr float kHalfPi = 1.5707963267948966f;

    if (spatialState_ == SpatialBypassState::Active) {
        // Steady-state Active: exact original expression (0.000e+00 0-ULP bit-exact parity!)
        for (int i = 0; i < kBlockSize; ++i) {
            float wL = wetL_[i] * modeGain;
            float wR = wetR_[i] * modeGain;

            if (transitionFadeSamples_ > 0) {
                const float f = 1.0f - static_cast<float>(transitionFadeSamples_) / static_cast<float>(transitionFadeTotal_);
                wL *= f;
                wR *= f;
                --transitionFadeSamples_;
            }

            const float dL = delayedDryL_[i] * userDryGain;
            const float dR = delayedDryR_[i] * userDryGain;
            oL[i] = dL + 1.0f * (wL - dL);
            if (nOut >= 2) {
                oR[i] = dR + 1.0f * (wR - dR);
            }
        }
        levelerSideL = delayedDryL_.data();
        levelerSideR = delayedDryR_.data();
    } else {
        const bool useEqualPower = (spatialTotalDelay > 0);
        for (int i = 0; i < kBlockSize; ++i) {
            float wL = wetL_[i] * modeGain;
            float wR = wetR_[i] * modeGain;

            if (spatialState_ != SpatialBypassState::WarmingToActive && transitionFadeSamples_ > 0) {
                const float f = 1.0f - static_cast<float>(transitionFadeSamples_) / static_cast<float>(transitionFadeTotal_);
                wL *= f;
                wR *= f;
                --transitionFadeSamples_;
            }

            if (spatialState_ == SpatialBypassState::WarmingToActive) {
                if (spatialWarmupRem_ > 0) {
                    --spatialWarmupRem_;
                    oL[i] = preObrDryL_[i] * userDryGain;
                    if (nOut >= 2) oR[i] = preObrDryR_[i] * userDryGain;
                    lvlSideL_[i] = preObrDryL_[i];
                    lvlSideR_[i] = preObrDryR_[i];
                    continue;
                }
                spatialState_ = SpatialBypassState::FadingToActive;
                transitionFadeSamples_ = 0;
                wL = wetL_[i] * modeGain;
                wR = wetR_[i] * modeGain;
            }

            if (spatialState_ == SpatialBypassState::FadingToActive) {
                spatialWetMix_ = std::min(1.0f, spatialWetMix_ + mixStep);
                if (spatialWetMix_ >= 1.0f) {
                    spatialWetMix_ = 1.0f;
                    spatialState_ = SpatialBypassState::Active;
                    const float dL = delayedDryL_[i] * userDryGain;
                    const float dR = delayedDryR_[i] * userDryGain;
                    oL[i] = dL + 1.0f * (wL - dL);
                    if (nOut >= 2) oR[i] = dR + 1.0f * (wR - dR);
                    lvlSideL_[i] = delayedDryL_[i];
                    lvlSideR_[i] = delayedDryR_[i];
                } else {
                    const float gWet = useEqualPower ? std::sin(kHalfPi * spatialWetMix_) : spatialWetMix_;
                    const float gDry = useEqualPower ? std::cos(kHalfPi * spatialWetMix_) : (1.0f - spatialWetMix_);
                    oL[i] = gDry * (preObrDryL_[i] * userDryGain) + gWet * wL;
                    if (nOut >= 2) oR[i] = gDry * (preObrDryR_[i] * userDryGain) + gWet * wR;
                    lvlSideL_[i] = gDry * preObrDryL_[i] + gWet * delayedDryL_[i];
                    lvlSideR_[i] = gDry * preObrDryR_[i] + gWet * delayedDryR_[i];
                }
            } else if (spatialState_ == SpatialBypassState::FadingToDirect) {
                spatialWetMix_ = std::max(0.0f, spatialWetMix_ - mixStep);
                if (spatialWetMix_ <= 0.0f) {
                    spatialWetMix_ = 0.0f;
                    oL[i] = preObrDryL_[i] * userDryGain;
                    if (nOut >= 2) oR[i] = preObrDryR_[i] * userDryGain;
                    lvlSideL_[i] = preObrDryL_[i];
                    lvlSideR_[i] = preObrDryR_[i];
                } else {
                    const float gWet = useEqualPower ? std::sin(kHalfPi * spatialWetMix_) : spatialWetMix_;
                    const float gDry = useEqualPower ? std::cos(kHalfPi * spatialWetMix_) : (1.0f - spatialWetMix_);
                    oL[i] = gDry * (preObrDryL_[i] * userDryGain) + gWet * wL;
                    if (nOut >= 2) oR[i] = gDry * (preObrDryR_[i] * userDryGain) + gWet * wR;
                    lvlSideL_[i] = gDry * preObrDryL_[i] + gWet * delayedDryL_[i];
                    lvlSideR_[i] = gDry * preObrDryR_[i] + gWet * delayedDryR_[i];
                }
            } else {
                // Active (reached mid-block via WarmingToActive -> FadingToActive -> Active cascade)
                const float dL = delayedDryL_[i] * userDryGain;
                const float dR = delayedDryR_[i] * userDryGain;
                oL[i] = dL + 1.0f * (wL - dL);
                if (nOut >= 2) oR[i] = dR + 1.0f * (wR - dR);
                lvlSideL_[i] = delayedDryL_[i];
                lvlSideR_[i] = delayedDryR_[i];
            }
        }
        if (spatialState_ == SpatialBypassState::FadingToDirect && spatialWetMix_ <= 0.0f) {
            spatialState_ = SpatialBypassState::DirectSleep;
        }
        if (spatialState_ == SpatialBypassState::WarmingToActive) {
            for (int s = 0; s < kRadarSectors; ++s) radar16[s] = 0.0f;
        }
        levelerSideL = lvlSideL_.data();
        levelerSideR = lvlSideR_.data();
    }
    for (int c = 2; c < nOut; ++c) {
        std::memset(outCh[c], 0, sizeof(float) * kBlockSize);
    }
    } // end if (!isDirectSleep)

    // 5. Post-Spatializer Volume Leveler (with aligned dry sidechain gate -> zero reverb pumping & zero wakeup freeze!)
    leveler_.process(oL, oR, levelerSideL, levelerSideR, kBlockSize, p.levelerStrength);
    meters_.levelerGainDb.store(leveler_.lastGainDb(), std::memory_order_relaxed);

    // Latch RT hearing-test routing state ONCE per block before Stage B -> Stage A (zero mid-block race!)
    const HearingTestRouteState htRoute = hearingTestGen_.activeRouteStateRt();
    const bool auditionPre = (htRoute == HearingTestRouteState::AuditionPreview);

    // Lock hpCalOnlyWhenSpatialOn strictly to audible spatial rendering (prevents early timbre shift during WarmingToActive!)
    const bool spatialActiveForHpCal =
        p.spatialEnabled &&
        spatialState_ != SpatialBypassState::DirectSleep &&
        spatialState_ != SpatialBypassState::WarmingToActive;

    // 5a. Stage B: Scene Flavor / Manual Pro-Q EQ (pure LTI filtering -> 0.000e+00 when OFF!)
    applyFlavorEq(outCh, std::min(nOut, 2), p);

    // Optional built-in AuditionPreview (gentle broadband chord loop) injected BEFORE PersonalHearingEq
    // so clicking "声音测试" on the "听觉" page lets you audition PersonalHearingEq, Strength & Balance live!
    if (auditionPre) {
        hearingTestGen_.processStereo(oL, oR, kBlockSize, !p.bypassAllEffects);
    }

    // 5b. Stage C: Personal L/R Independent Hearing Compensation EQ + Overall Balance (Headphones only -> 0.000e+00 OFF!)
    personalHearing_.update(p.personalHearingEnabled, p.personalHearingStrength,
                            p.personalHearingAbBypass, p.personalLeftDb, p.personalRightDb,
                            p.personalBalanceDb, p.personalHearingEpoch);
    personalHearing_.processStereo(oL, oR, kBlockSize);
    meters_.personalPreampDb.store(personalHearing_.lastSharedPreampDb(), std::memory_order_relaxed);

    // 5c. Lock-Free 240 ms Lease-Guarded Calibration Stimulus Generator (bypasses Leveler/flavorEq/personalEq;
    //     sits right BEFORE hpCalEq so active AutoEq headphone calibration remains ON during testing!)
    if (!auditionPre) {
        hearingTestGen_.processStereo(oL, oR, kBlockSize, !p.bypassAllEffects);
    }

    // 5d. Stage A: Dedicated Unified Headphone Hardware Calibration EQ (pure LTI clickless dual-bank!)
    applyUnifiedEq(outCh, std::min(nOut, 2), p, /*homeTheaterOut=*/false, spatialActiveForHpCal);

    // 5e. Unified Single-Pass Post-EQ Auto-Preamp + User Preamp (10 ms linear dB ramp -> ZERO crossfade double-preamp!)
    applyUnifiedPostEqPreamp(outCh, std::min(nOut, 2), p, /*homeTheaterOut=*/false, htRoute, spatialActiveForHpCal);

    // 6. Hidden Lookahead 4x True-Peak Safety Limiter (-1.0 dBTP) + Raw-Capture 50 ms Feedback Breaker
    //    Feedback breaker monitors raw capture input (`rawInPeak_`) so internal EQ / +12 dB user Preamp
    //    is cleanly brickwalled to -1.0 dBTP without ever falsely tripping permanent runaway mute!
    limiter_.process(outCh, std::min(nOut, 2), kBlockSize, true, rawInPeak_.data());

    // 7. Update atomic UI meters
    float pkOutL = 0.0f, pkOutR = 0.0f;
    double sqOut = 0.0;
    for (int i = 0; i < kBlockSize; ++i) {
        pkOutL = std::max(pkOutL, std::abs(oL[i]));
        pkOutR = std::max(pkOutR, std::abs(oR[i]));
        sqOut += 0.5 * (static_cast<double>(oL[i]) * oL[i] + static_cast<double>(oR[i]) * oR[i]);
    }
    outRmsAcc_ = 0.85f * outRmsAcc_ + 0.15f * static_cast<float>(sqOut / kBlockSize);

    meters_.inPeakL.store(pkInL, std::memory_order_relaxed);
    meters_.inPeakR.store(pkInR, std::memory_order_relaxed);
    meters_.outPeakL.store(pkOutL, std::memory_order_relaxed);
    meters_.outPeakR.store(pkOutR, std::memory_order_relaxed);
    meters_.inRmsDb.store(10.0f * std::log10(std::max(inRmsAcc_, 1e-10f)), std::memory_order_relaxed);
    meters_.outRmsDb.store(10.0f * std::log10(std::max(outRmsAcc_, 1e-10f)), std::memory_order_relaxed);
    meters_.limiterGrDb.store(limiter_.lastGainReductionDb(), std::memory_order_relaxed);
    meters_.feedbackTripped.store(limiter_.isFeedbackTripped() ? 1 : 0, std::memory_order_relaxed);
    const int hpReportedLat =
        (spatialState_ == SpatialBypassState::DirectSleep || spatialState_ == SpatialBypassState::WarmingToActive)
            ? limiter_.latencySamples()
            : (spatialTotalDelay + limiter_.latencySamples());
    meters_.algoLatencySamples.store(hpReportedLat, std::memory_order_relaxed);
    rtAlgoLatencySamples_.store(hpReportedLat, std::memory_order_relaxed);
    rtLatencyValid_.store(true, std::memory_order_release);
    for (int s = 0; s < kRadarSectors; ++s) {
        meters_.radarSector[s].store(radar16[s], std::memory_order_relaxed);
    }
}

}  // namespace spatial
