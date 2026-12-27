# SpatialStage v1.5 — Phase 2 (`.sofa -> 3OA MagLS` + 3OA SH Room) & UI Polish Final Hardened Plan (v2)

## 0. Red-Team Audit Summary (All 13 FATAL + 9 MAJOR + 8 MINOR Resolved)

### DSP / Acoustics / RT Hardening Resolutions
| ID | Original Flaw | Final Hardened Fix |
|---|---|---|
| **DSP-F1** | MagLS phase bootstrapping without head-center alignment splits LF/HF arrival by 0.5–3 ms and causes 1.2–2.4 kHz cancellation | Strip common integer onset; compute head-center delay $\tau_0 = \text{median}_i((t_{i,L}+t_{i,R})/2)$ and align all targets to $t=0$ before MagLS; crossover $f_1=1400\text{ Hz}, f_2=2800\text{ Hz}$ using **target-phase blending** (exact $|\mathbf{h}_e(k)|$, 6 MagLS iters above $f_2$) + shared L+R diffuse-field HF energy restoration. |
| **DSP-F2** | `Data.Delay` (in `origSr` samples) unscaled after resampling + missing `+256` resampler pad / coprime guard | Scale $d'_{i,e} = d_{i,e} \cdot (\text{targetSr} / \text{origSr})$; reuse `+256` zero-padded 2ch `obr::Resampler` with exact `origSr/targetSr` gain & standard-rate/coprime guard. |
| **DSP-F3** | Complex Nyquist bin corruption in `RealFFT::inverse()` + 192 kHz truncation | Enforce strictly real Nyquist sign $\hat{u}_i \in \{-1,+1\}$ & strictly integer $D_{\text{model}}$; scale `N_fft` (`1024` @ $\le 48\text{k}$, `2048` @ $88.2/96\text{k}$, `4096` @ $176.4/192\text{k}$) and `directTaps` (`512` @ $\le 48\text{k}$, `1024` @ $>48\text{k}$). |
| **DSP-F4** | Fibonacci `cos(35°)` boundary-ring weight explosion & $+17.5\text{ dB}$ missing south-pole polynomial blowup | Decouple coverage gate (un-extrapolated `cos(25°)` probe $\ge 65\%$ sphere coverage + $\lambda_{\min}/\lambda_{\max} > 5\times 10^{-4}$) from MagLS quadrature (**exact octahedral-symmetric Lebedev-302 grid** with exact $Y^T W Y = \text{diag}(\frac{1}{2n+1})$ + smooth missing-cap extrapolation toward azimuth-averaged lowest ring with ITD $\propto \cos(\text{el})/\cos(\text{minEl})$) + relative order-weighted Tikhonov $\lambda_q = \frac{1}{2n_q+1}\epsilon_0(1+0.25n_q^2)$. |
| **DSP-F5** | Pure diagonal 3OA late diffuse tail gives $\text{IACC}=+1.000$ (100% mono in-head reverb on center vocals!) | Pre-evaluate 24 uniform spherical dry HRIR pairs $(h_L(\Omega_j), h_R(\Omega_j))$ offline; scatter sparse velvet-noise pulses per SH channel $q$ across all 24 directions with order-dependent decay $d_n=\{1.0, 0.55, 0.25, 0.12\}$ -> exact physical head $\text{IACC}(f)$ and diffuse timbre, **0 extra RT CPU**. |
| **DSP-F6** | Pure diagonal early reflections map frontal $0^\circ$ vocal back to $0^\circ$ dead-center (mono comb filter) | Offline **Mirror + SH Rotation** using exact verified 48-entry ACN/SN3D parity table: $Y$-walls + yaw $\pm 38^\circ/\pm 58^\circ$ (exact $2\times 2$ $(m,-m)$ rotation), $Z$-floor/ceiling + pitch $\pm 25^\circ$ (via `obr::AmbisonicRotator`), $X$-rear + yaw $\pm 18^\circ$. |
| **DSP-F7** | Lazy-slot block-0 `activeMetricsRt()` race, dynamic resize UAF, clear-custom 1-block bounce | Allocate 4 fixed-size slots + RT buffers **once** off-RT on first 3D SOFA load (never resize/free until destructor); set `hasCustom3OAReady_` only after Slot 0 publish; `custom3OAToggle` calls `resetRtState()` (adopting `pendingSlot_`) BEFORE `activeMetricsRt()`; `[清除]` publishes `ObrDefault` BEFORE clearing `customSofa3OA_`. |
| **DSP-F8** | `WorkshopEngine` hardcodes `obrPool_` bass delay, `dirGainMatch`, & Lua room override mismatch | Add optional sentinel defaults `overrideBassDelaySamples=-1, overrideDirGainMatch=-1.0f` to `WorkshopEngine::processBlock` (`0.000e+00` OBR parity); store `builtRoom` in `CustomSofa3OAMetrics`, route Workshop `Direct` via `directSpec` and match `kWorkshopRoomTrimDb[builtRoom]`; GUI syncs `wsTel.activeRoom`. |
| **DSP-F9** | 4 missing `SpatialEngine` hooks: `currentAlgoLatencySamples()`, 3-way dry/bass delay, Radar audition double-clock/KU100 leak, room-mode LF delay | Update `currentAlgoLatencySamples()` & 3-way `obrPeak/activeLfDelay/activeLfGain`; gate OBR radar audition on `!useDiscretePinna && !useCustom3OA` and inject `audCh` into `shDir_` BEFORE `processDual3OA`; lock `peakDelaySamples`/`lowFreqDelaySamples`/polarity to **Direct** kernel. |
| **DSP-M1..M6** | Double HDF5 decompression, `Obr3OAPool` ref energy extraction, dry norm clamp, rate invalidation, 2-IFFT combined dual-pass, 10 ms fade | Shared `src/dsp/sofa_loader.h/.cpp` (single `mysofa_load_data` parse + fast lookup -> `< 180 ms` even on 41k-pt SOFA); measure OBR 3OA BS.1770 ref energy in `SpatialEngine::prepare()` via impulse probing (0 lines changed in `obr_pool.*`!); dry `[1e-3, 1e3]` clamp; sample-rate invalidation; single combined 2-IFFT `processDual3OA(..., hasDir)` + `fadeTotal = max(256, round(sr*0.010))`. |

### UI / Pixel-Math / State-Sync Hardening Resolutions
| ID | Original Flaw | Final Hardened Fix |
|---|---|---|
| **UI-F1** | Headphone EQ `plotH` raise overflows `##hp_right_card` at `1020×670` & `125% DPI` + pre-existing 2 dp toggle overlap | Fix `drawGuardRow` `togH = round(28 * dpiScale_)` (0 overlap!), tighten `tightV` micro-spacing, set `plotH = clamp(height * (compactPageH ? 0.175f : 0.220f), dp(80), dp(146))` -> `+10.5 dp` spare at `1020×670`, `+44 dp` spare at `1320×840` (toast-safe, 0 scrollbar!). |
| **UI-F2** | Hearing page Tier 5 horizontal overflow (`330 > 190 dp`) + Score Card dropped to Tier 3 (`155 < 162 dp`) + `pauseW` text clip | Set `botDesired = compact ? dp(221.0f) : dp(256.0f)` (`topCardH = 162.0 dp` preserves Tier 2 with all 4 bars!); dedicated full-width Row 6 status row (`cy + dp(22) <= botH`); `pauseW = CalcTextSize("暂停耳机优化").x + dp(16)`; 3-col short labels `MIT KEMAR \| SADIE II \| SONICOM`. |
| **UI-F3** | Pro-Q `tableH` clips Row #3, `##proq_canvas` steals Preamp/preset clicks, popup ID-stack break, extreme button aspect ratios | `hdrH=38, rowH=38, tableH=164` (`exact 3.00 rows`, 0 clipping!); `canvasW = contentW - presetColW - presetGap`, `##proq_canvas` strictly `canvasW - preColW`; NO `BeginChild` around preset buttons + right-anchored `##proq_preset_menu`; glass-framed capped-38dp right preset card (`canvasH >= 280`) vs integer-snapped tight column (`canvasH < 280`). |
| **UI-F4** | Startup misses 3OA load; Blue↔Green & Game Auto-Preset bypass room rebuild; `[清除]` doesn't clear 3OA; lazy null deref | Unified `engine_.loadCustomPinnaFromPath()` & `engine_.clearCustomPinna()`; extract `syncPinnaRoomIfNeeded()` called before EVERY `publishParams()` in `pushParamsAndSave()`, `updateBlueGreenStateMachine()`, `updateGamePresetStateMachine()`, and Workshop room sync; dual-engine `rebuildActivePinnaSlot()`; null-guard `activeMetricsRt()`. |
| **UI-M1..M3** | `DolbySegmented` outer-disable false tooltip & disabled cyan fill; Radar 3OA vs Discrete conflict; Game wet BRIR & Advanced `diffAmbActive`/tag collisions; 10-file `pinnaHotkey` blast radius | Guard `disabledTips` with `!dis && segDis`, suppress cyan fill (`sel = !segDis && (*selected == i)`), dimmed disabled contrast + `BeginDisabled` per item; fix `gui_radar.cpp`, `Game` wet BRIR disable, `gui_advanced_page.cpp`, OSD mode string, `renderPinnaQuickPill(idSuffix)`, and clean 10-file `pinnaHotkey` removal + legacy INI test in `audio_bridge_tests.cpp`. |

---

## 1. Exact File Architecture & Implementation Steps

### Step 5 — Phase 2 DSP Implementation (`0.000e+00` OBR Parity)
1. **New `src/dsp/sofa_loader.h` & `src/dsp/sofa_loader.cpp`**:
   - Shared single-pass RAII `mysofa_load_data` wrapper (`ParsedSofaData` owning `MYSOFA_HRTF*` via `std::unique_ptr`), explicit AES69 validation, orthonormal listener frame `(fwd, left, upOrtho)`, radius-shell selection (`rShell`, `shellMeas`), `delayMode`, `rawSr`, and `snapStandardRate()`.
   - Reused by BOTH `Discrete71Convolver` and `CustomSofa3OADecoder` -> single HDF5 decompression per load, 100% consistent coordinate system!
2. **New `src/dsp/custom_sofa_3oa.h` & `src/dsp/custom_sofa_3oa.cpp`**:
   - Exact 302-point Lebedev octahedral-symmetric quadrature table (`O_h` 9 generator orbits -> 302 exact points & positive weights summing to 1.0, exact orthogonality up to degree 29!).
   - `supports3OA` coverage gate (un-extrapolated `cos(25°)` probe $\ge 65\%$ coverage, `maxEl >= +30°`, `minEl <= -20°`, `>= 4` elevation bands, max horizontal gap `<= 45°`, `SelfAdjointEigenSolver` $\lambda_{\min}/\lambda_{\max} > 5\times 10^{-4}$).
   - Fast $z$-sorted / bucketed nearest-neighbor lookup (`< 1 ms` at $M = 41,527$) + smooth missing-cap extrapolation toward azimuth-averaged lowest ring with ITD $\propto \cos(\text{el})/\cos(\text{minEl})$.
   - Exact MagLS compiler (`DSP-F1/F2/F3/F4`): 2ch `obr::Resampler` (+256 pad, `origSr/targetSr` gain, coprime guard) -> head-center $\tau_0$ alignment -> $f_1=1400\text{ Hz}, f_2=2800\text{ Hz}$ target-phase-blended MagLS (6 iters above $f_2$) -> strictly real Nyquist -> shared L+R diffuse-field HF energy restoration -> integer $D_{\text{model}}$ -> smooth edge fade -> BS.1770 dry normalization (`[1e-3, 1e3]`) -> Direct `peakDelaySamples`, `lowFreqDelaySamples`, `frontalLowFreqGain` (with 200–500 Hz HPF fallback), `frontalVocalGain`.
   - Offline 3OA SH-BRIR builder (`DSP-F5/F6`):
     - 12 3D shoebox image-source early reflections using exact verified 48-entry ACN/SN3D parity signs + yaw/pitch SH rotation (via exact $2\times 2$ yaw + `obr::AmbisonicRotator` pitch) + air absorption LPF.
     - 24-direction uniform icosahedral/Lebedev isotropic velvet-noise late diffuse tail per SH channel $q$ with order-dependent decay $d_n = \{1.0, 0.55, 0.25, 0.12\}$ -> realistic physical head $\text{IACC}(f)$ even on center vocals!
     - Frequency-dependent BRIR Decay Trimming (`pinnaDecayPct` 20..100%), `-70 dB` partition pruning (`<= 64` parts), BS.1770 room loudness match (`[0.25, 4.0]`), locked Direct delay/polarity.
   - Lazy 4-slot lock-free 2-IFFT Shared-FDL RT engine (`DSP-F7/M4`): allocated ONCE on first 3D SOFA compile, never resized/freed until destructor; combined 2-IFFT `processDual3OA(shAmb, shDir, hasDir, outL, outR)` with automatic `dirActiveBlocks_` drain and 10 ms sample-rate-invariant raised-cosine slot crossfade.
3. **Update `src/dsp/discrete_pinna.h/.cpp`**:
   - Add `loadCustomSofaFromParsed(const ParsedSofaData&, const std::string& label)` (keep `loadCustomSofaFromMemory` delegating to it so all existing tests stay 100% compatible!).
   - Add `PinnaWavLoadResult::supports3OA` flag.
4. **Update `src/dsp/workshop_engine.h/.cpp` & `src/dsp/spatial_engine.h/.cpp` & `src/dsp/spatial_types.h` & `CMakeLists.txt`**:
   - Add `SpatialMeters::activeCustom3OA`, `SpatialEngine::loadCustomPinnaFromPath()`, `SpatialEngine::clearCustomPinna()`, `SpatialEngine::customSofa3OA()` / `customSofa3OAMut()`.
   - Measure OBR 3OA reference BS.1770 energies (`Direct/Ambient/Reverberant`) in `SpatialEngine::prepare()` via impulse probing (0 changes to `obr_pool.*`!).
   - Wire `useCustom3OA` in `SpatialEngine::processBlock()`, `currentAlgoLatencySamples()`, Workshop bass/dirMatch overrides, and Radar audition (`audCh`) pre-decode injection.

### Step 6 — All UI Refinements & `pinnaHotkey` Removal
1. **`src/app/ui_widgets.h/.cpp`**: Extend `DolbySegmented` with defaulted `disabledMask` & `disabledTips` (`!dis && segDis`, dimmed sunken look, `sel = !segDis && (*selected == i)`).
2. **Clean 10-file `pinnaHotkey` removal**: `tray_and_hotkey.h/.cpp`, `main.cpp`, `gui_app.h/.cpp`, `gui_settings_page.cpp`, `gui_ear_page.cpp`, `config_store.h/.cpp` (legacy INI no-op), `tests/audio_bridge_tests.cpp`.
3. **`src/app/gui_app.h/.cpp` & `src/app/gui_ui_state.h`**: Unified `loadCustomPinnaFromPath` startup restore, `syncPinnaRoomIfNeeded()` on every `publishParams` path (incl. Blue↔Green, Game Auto-Preset, Workshop room), dual-engine `rebuildActivePinnaSlot()`, OSD mode sync, `UiFrameFingerprint` wake fields.
4. **`src/app/gui_soundstage_pages.cpp`, `src/app/gui_advanced_page.cpp`, `src/app/gui_radar.cpp`**:
   - Fix `虚拟声场` spacing bug (`lblY + (compact ? dp(20) : dp(24))`).
   - Add clickable title-right ear-model / room status pills + `disabledMask` + `AllowWhenDisabled` hover tooltips across Music/Custom/Movie/Game/Advanced.
   - Fix `gui_radar.cpp` `activeCustom3OA` vs `discretePinnaActive` rendering.
5. **`src/app/gui_ear_page.cpp`**:
   - `botDesired = compact ? dp(221) : dp(256)` (Score Card Tier 2 preserved at `1020×670` & `125% DPI`!).
   - Clear 2-tier right card: `默认空间引擎（内置 KU100 · 全景声）` -> 3-col `MIT KEMAR | SADIE II | SONICOM` -> persistent local slot -> Decay slider (synced to `activeCustom3OA` taps & enabled whenever `!isDryHrir || room != Direct || earlyRef`) -> left-only `早反射外化` toggle -> dedicated Row 6 status/Impulcifer row (fixed `pauseW`).
   - Harmonize left card bottom spacing.
6. **`src/app/gui_eq_proq.cpp`**:
   - Move 7 quick presets to right vertical column (`presetColW = narrowTopBar ? dp(96) : dp(112)`, glass-framed when `canvasH >= 280`, exact integer-snapped tight layout when `< 280`, no `BeginChild`, right-anchored `##proq_preset_menu`).
   - Update `canvasW`, `p1.x`, `##proq_canvas` hit rect, and top-pill safe floor (`dp(96)`).
   - Shrink bottom table to exact 3.00 rows (`hdrH = 38`, `rowH = 38`, `tableH = 164`).
7. **`src/app/gui_eq_headphone.cpp`**:
   - Fix `drawGuardRow` `togH = round(28 * dpiScale_)` (0 toggle overlap!) + tighten `tightV` micro-spacing + raise `plotH = clamp(height * (compactPageH ? 0.175f : 0.220f), dp(80), dp(146))`.

### Step 7 — Comprehensive Verification Gates
1. `dsp_tests.exe` (default CI mode + 44-file local corpus):
   - Phase 2 `Test 28`: 3D spherical coverage gate (MIT KEMAR / CIPIC / SADIE II / LISTEN / Mesh2HRTF / `latTestAziBeRTA` `supports3OA == true`; horizontal-only `TU-Berlin 0.5m` & wet BRIR `supports3OA == false`), **MagLS vs naive LS HF retention** (`|DF_MagLS - DF_True| <= 1.5 dB` and `MagLS - NaiveLS >= +3.5 dB`), 3OA `+90°/-90°/0°` ITD & ILD, **center-vocal 3OA room late-tail $\text{IACC}_{\text{HF}} < 0.35$** (proves non-mono envelopment!), BS.1770 loudness parity across Direct/Ambient/Reverberant/Decay & vs OBR KU100 (`< 1.0 dB`), compile latency `< 400 ms` even on 41,527-pt `latTestAziBeRTA`, **0 RT allocs** across `WideStage3OA` + `Workshop` + hot-swaps, and **`0.000e+00` bit-exact OBR parity** across 2.0, Native 7.1, and Workshop!
2. `audio_bridge_tests.exe` (incl. legacy `pinnaHotkey*` INI tolerance test).
3. `calibrate_modes.exe` (0.00 dB unchanged).
4. `SpatialStage.exe --smoke-test` (`exit = 0`).
5. Zero new DLLs, clean `git diff`, zero personal paths.
