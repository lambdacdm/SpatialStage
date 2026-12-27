# SpatialStage — Phase 1 Native `.sofa` Discrete 14ch Import Plan (Final Hardened v2)

> **Status**: Finalized after dual independent Red-Team audits (DSP/SOFA/Security Red Team + Build/CI/UI/Parity Red Team; 9 `[FATAL]` + 14 `[MAJOR]` findings resolved before coding).  
> **Scope**: Phase 1 ONLY — Native AES69 `.sofa` (`SimpleFreeFieldHRIR`) import into the existing `Discrete71Convolver` (14ch OLS PFFFT backend).  
> **Hard Invariants**:
> 1. **Bit-exact `0.000e+00` zero change** to default OBR 3OA (`WideStage3OA`, `WideStage71OBR`, `VirtualStereo20`, `Native 7.1 OBR`, `Workshop`), built-in `KEMAR/SADIE II/SONICOM`, existing `14ch/7ch WAV` import, EQ, and Personal Hearing.
> 2. **Zero UI layout change** (no new tabs, cards, or sliders; zero scrollbars across `1020x670..4K` and `100%..200%` DPI).
> 3. **Zero RT heap allocations** on the audio thread; `libmysofa` executes strictly on the UI/worker thread under `buildMu_`.
> 4. **CI-fast & Zero runtime DLLs**: pure-C static `zlib` inflate (~1.5 MB SHA256-pinned archive) + sparse-checked-out hardened `libmysofa v1.3.5` (~5 MB, commit-SHA verified, 8 pure-C HDF5 reader files only, ~150 KB binary delta).

---

## 1. Red-Team Audit Summary & Key Architectural Upgrades (v1 → v2)

| ID | Red-Team Catch | v2 First-Principles Fix |
|---|---|---|
| **DSP-F1 / Build-F1** | `libmysofa` `kdtree.c` recursive BST stack overflow (`0xC00000FD`), `neighbors.c` multi-second STA UI freeze on `M=14400`, `lookup.c` `FLT_MIN` & `/0` bugs | **Drop `kdtree.c`, `lookup.c`, `neighbors.c`, `interpolate.c`, `check.c`, `spherical.c` completely.** Compile ONLY the **8 pure-C HDF5 reader files** (`superblock`, `dataobject`, `btree`, `fractalhead`, `gunzip`, `gcol`, `reader`, `tools`). Replace with an `O(M)` `<0.5 ms` zero-recursion C++ horizontal-ring 7-speaker extractor. |
| **DSP-F2** | `interpolate.c` NULL `DataDelay` crash, signed `int` overflow, `/0 -> NaN`, and **6–12.5 kHz comb-filtering nulls** on baked-ITD neighbors | Snap directly within `<= 0.5°`; otherwise bracket `(lo, hi)` (up to `30°` for CIPIC), cross-correlation time-align direct peaks per ear before linear IR blend, and interpolate total delay safely using `size_t` indexing. |
| **DSP-F3** | Upstream HDF5 parser 4 GiB `calloc` OOM bombs, unbounded COMPOUND/LIST/FHIB recursion, `child_indirect_block` typo, MSVC Debug `isdigit` abort, 32-bit `long` seek, `getHrtf` attribute leak, 32 MiB OHDR cap | Surgical `patches/libmysofa-hardening.patch`: 256 MiB alloc caps with overflow-safe products (covers 41,527-pt float64 grids while blocking multi-GB bombs), 64 MiB OHDR cap, `int64_t` seek/tell, `recursive_counter` guards, `isdigit((unsigned char)*p)`, `mysofa_free(hrtf)` on error, 32-bit float + 64-bit double `getArray()`, iterative `gcolFree()`. |
| **DSP-F4** | Missing `obr::Resampler` impulse gain scaling (`origSr / targetSr`) + unnormalized raw SOFA gain breaking `applyDryEarlyReflections()` DRR & saturating `±12 dB` `normGain` | Apply exact `origSr / targetSr` gain compensation after `obr::Resampler`, and BS.1770 pre-normalize raw 14ch SOFA IRs to `refBinauralEnergy_` (rejecting near-silent IRs) before caching into `customRawIr14_`. |
| **DSP-M1 / M2 / M3 / M5** | Radian units / `ListenerPosition` / `ListenerView` / `ListenerUp` blind spots; 21-tap Blackman `-2 dB` HF ILD bias; dry/wet classification & zero-padded HRIR aborting early reflections; 60 Hz HPF SOFA bass-bypass drop | Explicit C++ SOFA metadata & orthonormal listener frame transform; **65-tap Kaiser (`β=7.0`)** fractional sinc delay (`<0.01 dB` to `0.45*fs`); per-channel `tPeak[ch] + 8 ms` vs `-35 dB` dry/wet classification + silence strip + dry tail trim; SOFA-only `200–500 Hz` fallback for 60 Hz HPF bass bypass. |
| **Build-F2 / F3 / F5** | 199 MB full `libmysofa` download in CI; `mysofa_load_data` non-fatal `*err` overwrite on user variables; `1020x670` & `125% DPI` toast invisibility | Sparse-checkout `third_party/libmysofa` in `setup_deps.ps1` (~5 MB, exact SHA `6cc5b15a` verified) + `zlib v1.3.1` SHA256-pinned `URL` (1.5 MB); RAII-wrap `hrtf` immediately and check `hrtf != nullptr`; reserve `hasEarStatusRow` for active toasts in `gui_ear_page.cpp`. |
| **Build-M1–M8** | Throwing `exists()` on disconnected drive; stale `customIsSofa_`; green popup & custom pill text overflow; `110 ms` toast duration on dry HRIR; MSVC `/utf-8` `C4828` on `portable_endian.h`; `config.h` header leak; `kdtree` license | Non-throwing `exists(p, ec)` + revert toast; reset/propagate `customIsSofa_`; fix pill widths & raw duration in toast; `/W0 /wd4828` + split `public/` vs `private/` generated headers; fix `gui_app.cpp:313` dry-HRIR room sync; drop `kdtree.c` and document `libmysofa` (BSD-3) + `zlib` in `THIRD_PARTY_LICENSES.txt`. |

---

## 2. File Change Plan

1. **Dependencies & Build**:
   - `patches/libmysofa-hardening.patch` & `patches/README.md`
   - `scripts/setup_deps.ps1` (add step `[4/4]` sparse checkout of `libmysofa` @ `6cc5b15a` + idempotent patch)
   - `cmake/mysofa.cmake` (`zlib_inflate_static` 6 files + `mysofa_static` 8 files, C11, `/W0 /wd4828`, split public/private headers)
   - `CMakeLists.txt` (`include(cmake/mysofa.cmake)`, `spatial_dsp PRIVATE mysofa_static`, `dsp_tests PRIVATE SPATIAL_MYSOFA_TEST_DIR`)
   - `.gitignore` (`third_party/libmysofa/`, `*.sofa`), `THIRD_PARTY_LICENSES.txt`, `README.md`
2. **DSP (`src/dsp/discrete_pinna.h`, `src/dsp/discrete_pinna.cpp`)**:
   - `PinnaSlotMetrics::isSofaFile`, `PinnaWavLoadResult::{isSofaFile, sofaMeasurements}`, `Discrete71Convolver::{loadCustomFileFromPath, loadCustomSofaFromPath, loadCustomSofaFromMemory}`
   - Full hardened SOFA parser, listener-frame geometry, `O(M)` delay-aligned horizontal-ring 7-speaker extractor, 65-tap Kaiser fractional delay, `obr::Resampler` + `origSr/targetSr` + coprime guard, dry/wet classification + BS.1770 pre-norm, SOFA-only 60 Hz HPF guard.
3. **UI & Startup (`src/app/gui_app.cpp`, `src/app/gui_ear_page.cpp`, `src/app/gui_soundstage_pages.cpp`)**:
   - Safe startup reload via `loadCustomFileFromPath` with `std::error_code` and missing-file toast; dry-HRIR room-change sync fix.
   - Unified `.wav`/`.sofa` open dialog, `"导入耳模"` button, honest raw-duration toast, reserved toast height (`1020x670..4K`), fixed custom pill & green popup widths, dry `.sofa` excluded from Impulcifer AutoEq warning.
4. **Verification (`tests/dsp_tests.cpp`)**:
   - Real SOFA suite (`MIT_KEMAR`, `CIPIC_itdInDelayField`, `Pulse`, `fail-issue-*` in CI + full local 40-file scratch torture suite including `H20` SADIE II, `Mesh2HRTF`, `LISTEN`, `TU-Berlin` 42 MB multi-radius, `D1_48K`, all 20+ `fail-issue-*`).
   - Synthetic adversarial suite: 4 GiB chunked OOM bomb, `M=20000` duplicate coordinates, `radian` units, non-zero `ListenerPosition`, absent & `I,R` `Data.Delay`, `96/192 kHz` resampling gain parity, 60–120 Hz LR4 crossover check, Chinese Unicode path round-trip, `SpatialEngine` 0 RT allocs + `reset()` bit-exact `0.000e+00` OBR parity.
   - Full regression: `dsp_tests.exe`, `audio_bridge_tests.exe`, `SpatialStage.exe --smoke-test`.
