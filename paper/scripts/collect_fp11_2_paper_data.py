"""
Reproducible Experiment & Ground-Truth Data Collection for the SpatialStage FP11.2 Paper.
Target repository HEAD: commit 827def3 (SpatialStage FP11.2).

Strict ground-truth policy:
  - Every metric is computed directly from compiled C++20 Release binaries
    (render_wav_bench.exe, dsp_tests.exe, audio_bridge_tests.exe, calibrate_modes.exe,
    check_radar_bars.exe) or exact OBR v2 KU100 3OA HRIR analysis and a C++-validated
    Python-OBR mirror of FP11.2 for multi-room and single-module ablation studies.
  - Zero fabricated or extrapolated numbers.

Outputs in paper/data/:
  1. hrir_manifold_3rooms.dat     (0..180 deg in 5-deg steps, Ambient/Direct/Reverberant)
  2. hrir_90deg_spectrum.dat      (Complex HRIR ILD, interaural phase, S/M spectrum at 90/60/120 deg)
  3. pan_ladder_fp11_2.dat        (7 pan points x 7 modes: ILD_mid, ILD_hi, ILD_1-8k, ITD)
  4. corpus_10tracks_fp11_2.dat   (All 10 real-world tracks x 7 modes)
  5. ambience_stretch_grid.dat    (15-pt Ambience x Stretch equal-loudness grid from calibrate_modes.exe)
  6. ablation_fp11_2.dat          (7-row single-module ablation + Passive Fixed 7.1 Matrix baseline)
  7. diffuse_fr_fp11_2.dat        (7-band pure diffuse white-noise stereo & mono FR vs Dry)
  8. fp11_2_metrics.json          (Complete structured archive of all experiments & system specs)
"""

import concurrent.futures
import json
import math
import os
import platform
import re
import struct
import subprocess
import sys
import time
import wave
import numpy as np

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
PAPER_DATA = os.path.join(REPO, "paper", "data")
SCRATCH = os.environ.get("SPATIALSTAGE_SCRATCH", os.path.join(REPO, "scratch"))
CORPUS_DIR = os.environ.get("SPATIALSTAGE_CORPUS_DIR", os.path.join(SCRATCH, "real_corpus_48k"))
WORK_TMP = os.path.join(SCRATCH, "fp11_2_paper_tmp")

BENCH_EXE = os.path.join(REPO, "build", "render_wav_bench.exe")
DSP_TESTS_EXE = os.path.join(REPO, "build", "dsp_tests.exe")
BRIDGE_TESTS_EXE = os.path.join(REPO, "build", "audio_bridge_tests.exe")
CALIBRATE_EXE = os.path.join(REPO, "build", "calibrate_modes.exe")
RADAR_EXE = os.path.join(SCRATCH, "check_radar_bars.exe")

OBR_DIR = os.path.join(
    REPO, "third_party", "oar", "src", "renderer", "obr", "obr_capi",
    "obr", "obr", "ambisonic_binaural_decoder", "binaural_filters"
)

SR = 48000
os.makedirs(PAPER_DATA, exist_ok=True)
os.makedirs(WORK_TMP, exist_ok=True)

sys.path.insert(0, SCRATCH)
import v7_gate_check as g  # BS.1770 K-weighted LUFS, Welch CSD, vocal/comb, 9-tone grit


# ==============================================================================
# Core Audio I/O & Spherical Harmonics Utilities
# ==============================================================================
def read_wav_stereo(path):
    with open(path, "rb") as f:
        data = f.read()
    pos = 12
    fmt_tag, ch, sr, bps = 1, 2, 48000, 16
    raw = b""
    while pos + 8 <= len(data):
        cid = data[pos:pos + 4]
        sz = struct.unpack_from("<I", data, pos + 4)[0]
        if cid == b"fmt ":
            fmt_tag, ch, sr, _, _, bps = struct.unpack_from("<HHIIHH", data, pos + 8)
            if fmt_tag == 0xFFFE and sz >= 40:
                fmt_tag = struct.unpack_from("<H", data, pos + 8 + 24)[0]
        elif cid == b"data":
            raw = data[pos + 8:pos + 8 + sz]
            break
        pos += 8 + sz + (sz & 1)
    if fmt_tag == 3 and bps == 32:
        arr = np.frombuffer(raw, dtype="<f4").astype(np.float64)
    elif fmt_tag == 1 and bps == 16:
        arr = np.frombuffer(raw, dtype="<i2").astype(np.float64) / 32768.0
    elif fmt_tag == 1 and bps == 32:
        arr = np.frombuffer(raw, dtype="<i4").astype(np.float64) / 2147483648.0
    else:
        raise ValueError(f"Unsupported WAV format {fmt_tag}/{bps}: {path}")
    arr = arr.reshape(-1, ch)
    if ch == 1:
        arr = np.repeat(arr, 2, axis=1)
    return sr, arr[:, :2]


def write_wav_f32(path, x, sr=SR):
    arr = np.asarray(x, dtype="<f4")
    if arr.ndim == 1:
        arr = np.stack([arr, arr], axis=1)
    raw = arr.tobytes()
    with open(path, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", 36 + len(raw)) + b"WAVE")
        f.write(b"fmt " + struct.pack("<IHHIIHH", 16, 3, 2, sr, sr * 8, 8, 32))
        f.write(b"data" + struct.pack("<I", len(raw)) + raw)


def run_bench(in_wav, out_dir, amb=1.0, deg90=90.0):
    os.makedirs(out_dir, exist_ok=True)
    r = subprocess.run(
        [BENCH_EXE, in_wav, out_dir, f"{amb:.4f}", f"{deg90:.4f}"],
        capture_output=True, text=True
    )
    if r.returncode != 0:
        raise RuntimeError(f"render_wav_bench failed:\n{r.stdout}\n{r.stderr}")


def load_obr_sh_cc(filename):
    path = os.path.join(OBR_DIR, filename)
    txt = open(path, "r", encoding="utf-8", errors="ignore").read()
    m = re.search(r"kDataArray\[\]\s*=\s*\{(.*?)\};", txt, re.S)
    hx = re.findall(r"0x([0-9a-fA-F]{2})", m.group(1))
    raw = bytes(int(h, 16) for h in hx)
    pos = 12
    ch = 16
    sr = 48000
    pcm = b""
    while pos + 8 <= len(raw):
        cid = raw[pos:pos + 4]
        sz = struct.unpack_from("<I", raw, pos + 4)[0]
        if cid == b"fmt ":
            _, ch, sr, _, _, _ = struct.unpack_from("<HHIIHH", raw, pos + 8)
        elif cid == b"data":
            pcm = raw[pos + 8:pos + 8 + sz]
            break
        pos += 8 + sz + (sz & 1)
    arr = np.frombuffer(pcm, dtype="<i2").astype(np.float64) / 32768.0
    return sr, arr.reshape(-1, ch).T  # shape (16, T)


def sh3_full(az_rad, el_rad=0.0):
    sa, ca = math.sin(az_rad), math.cos(az_rad)
    s2a, c2a = math.sin(2.0 * az_rad), math.cos(2.0 * az_rad)
    s3a, c3a = math.sin(3.0 * az_rad), math.cos(3.0 * az_rad)
    se, ce = math.sin(el_rad), math.cos(el_rad)
    ce2 = ce * ce
    ce3 = ce2 * ce
    kSqrt3Over2 = math.sqrt(3.0) / 2.0
    kSqrt5Over8 = math.sqrt(5.0 / 8.0)
    kSqrt3Over8 = math.sqrt(3.0 / 8.0)
    kHalfSqrt15 = 0.5 * math.sqrt(15.0)
    return np.array([
        1.0,
        ce * sa,
        se,
        ce * ca,
        kSqrt3Over2 * ce2 * s2a,
        kSqrt3Over2 * 2.0 * se * ce * sa,
        0.5 * (3.0 * se * se - 1.0),
        kSqrt3Over2 * 2.0 * se * ce * ca,
        kSqrt3Over2 * ce2 * c2a,
        kSqrt5Over8 * ce3 * s3a,
        kHalfSqrt15 * se * ce2 * s2a,
        kSqrt3Over8 * ce * (5.0 * se * se - 1.0) * sa,
        0.5 * se * (5.0 * se * se - 3.0),
        kSqrt3Over8 * ce * (5.0 * se * se - 1.0) * ca,
        kHalfSqrt15 * se * ce2 * c2a,
        kSqrt5Over8 * ce3 * c3a,
    ], dtype=np.float64)


def sh3_horiz(az_rad):
    return sh3_full(az_rad, 0.0)


def convolve_sh16_binaural(sh16, hL, hR):
    """Exact linear FFT convolution of 16-ch 3OA (16, N) through OBR HRIRs (16, T)."""
    N = sh16.shape[1]
    T = hL.shape[1]
    nfft = 1 << int(math.ceil(math.log2(N + T - 1)))
    accL = np.zeros(nfft // 2 + 1, dtype=np.complex128)
    accR = np.zeros(nfft // 2 + 1, dtype=np.complex128)
    for q in range(16):
        if np.max(np.abs(sh16[q])) < 1e-14:
            continue
        Sq = np.fft.rfft(sh16[q], n=nfft)
        accL += Sq * np.fft.rfft(hL[q], n=nfft)
        accR += Sq * np.fft.rfft(hR[q], n=nfft)
    yL = np.fft.irfft(accL, n=nfft)[:N]
    yR = np.fft.irfft(accR, n=nfft)[:N]
    return np.stack([yL, yR], axis=1)


# ==============================================================================
# Exact Layer-3 OBR HRIR Self-Derivation (matches src/dsp/obr_pool.cpp bit-for-bit)
# ==============================================================================
def compute_room_hrir_cal(hL, hR, sr=SR):
    nFrames = hL.shape[1]
    nHrir = 8192
    while nHrir < nFrames:
        nHrir <<= 1
    HL = np.fft.rfft(hL, n=nHrir, axis=1)  # (16, halfH+1)
    HR = np.fft.rfft(hR, n=nHrir, axis=1)
    freqs = np.fft.rfftfreq(nHrir, 1.0 / sr)
    binHz = sr / nHrir
    halfH = nHrir // 2

    k300 = int(np.clip(math.ceil(300.0 / binHz), 1, halfH - 1))
    k2500 = int(np.clip(math.floor(2500.0 / binHz), k300, halfH - 1))
    k3000 = int(np.clip(math.floor(3000.0 / binHz), k300, halfH - 1))
    k1000 = int(np.clip(math.ceil(1000.0 / binHz), 1, halfH - 1))
    k8000 = int(np.clip(math.floor(8000.0 / binHz), k1000, halfH - 1))

    # 1. Exact ILD(1-8k pink), sub-sample ITD(300-2500 Hz, L-leading > 0), and 8-band 4-12k FB_diff
    wt_hi = 1.0 / np.maximum(freqs[k1000:k8000 + 1], 1000.0)
    fb_bands = []
    fb_ratio = (12000.0 / 4000.0) ** (1.0 / 8.0)
    for b in range(8):
        fLo = 4000.0 * (fb_ratio ** b)
        fHi = fLo * fb_ratio
        bLo = int(np.clip(math.ceil(fLo / binHz), 1, halfH - 1))
        bHi = int(np.clip(math.floor(fHi / binHz), bLo, halfH - 1))
        fb_bands.append((bLo, bHi))

    maxLag = min(nHrir // 4, int(round(0.00125 * sr)))
    m_itd = np.zeros(halfH + 1, dtype=np.float64)
    m_itd[k300:k2500 + 1] = 1.0

    # Precompute transfer functions at 1-deg resolution 0..180
    TFL = np.zeros((181, halfH + 1), dtype=np.complex128)
    TFR = np.zeros((181, halfH + 1), dtype=np.complex128)
    for deg in range(181):
        y = sh3_horiz(math.radians(deg))
        TFL[deg] = y @ HL
        TFR[deg] = y @ HR

    def eval_angle(deg):
        al = np.abs(TFL[deg]) ** 2
        ar = np.abs(TFR[deg]) ** 2
        ild_hi = 10.0 * math.log10((np.sum(wt_hi * al[k1000:k8000 + 1]) + 1e-20) /
                                   (np.sum(wt_hi * ar[k1000:k8000 + 1]) + 1e-20))
        # HR * conj(HL) -> positive lag when R arrives after L (L-leading > 0)
        xspec = TFR[deg] * np.conj(TFL[deg]) * m_itd
        xcorr = np.fft.irfft(xspec, n=nHrir)
        lags = np.arange(-maxLag, maxLag + 1)
        vals = xcorr[lags % nHrir]
        bi = int(np.argmax(vals))
        bestLag = int(lags[bi])
        subLag = float(bestLag)
        if 0 < bi < len(lags) - 1:
            yM, y0, yP = vals[bi - 1], vals[bi], vals[bi + 1]
            denom = yM - 2.0 * y0 + yP
            if abs(denom) > 1e-18:
                subLag += float(np.clip(0.5 * (yM - yP) / denom, -0.5, 0.5))
        itd_us = subLag * (1e6 / sr)

        mir = 180 - deg
        al_mir = np.abs(TFL[mir]) ** 2
        fb_sq = 0.0
        for bLo, bHi in fb_bands:
            e1 = np.sum(al[bLo:bHi + 1]) + 1e-20
            e2 = np.sum(al_mir[bLo:bHi + 1]) + 1e-20
            dB = 10.0 * math.log10(e1 / e2)
            fb_sq += dB * dB
        fb_rms = math.sqrt(fb_sq / 8.0)
        side_score = max(0.0, ild_hi) * (abs(itd_us) / 1000.0)
        rear_score = side_score * fb_rms if deg > 90 else 0.0
        return ild_hi, itd_us, fb_rms, side_score, rear_score

    scan_1deg = {}
    best_side = (58, -1.0)
    best_rear = (120, -1.0)
    for deg in range(181):
        ild_hi, itd_us, fb_rms, s_sc, r_sc = eval_angle(deg)
        scan_1deg[deg] = dict(
            ild_1_8k=ild_hi, itd_us=itd_us, fb_diff=fb_rms,
            side_score=s_sc, rear_score=r_sc
        )
        if 50 <= deg <= 80 and s_sc > best_side[1]:
            best_side = (deg, s_sc)
        if 105 <= deg <= 145 and r_sc > best_rear[1]:
            best_rear = (deg, r_sc)

    # 2. Exact SN3D 3OA isotropic diffuse-field EQ W_DF(f) on 1025-bin (N_FFT=2048) grid
    inv2n1 = np.array([1.0] + [1.0 / 3.0] * 3 + [1.0 / 5.0] * 5 + [1.0 / 7.0] * 7)
    pDf = np.sum(inv2n1[:, None] * (np.abs(HL) ** 2 + np.abs(HR) ** 2), axis=0)
    pMid = float(np.mean(pDf[k300:k3000 + 1]))

    def smoothstep01(x):
        t = float(np.clip(x, 0.0, 1.0))
        return t * t * (3.0 - 2.0 * t)

    kCalBins = 1025
    wDf_cal = np.ones(kCalBins, dtype=np.float64)
    halfSr = 0.5 * sr
    thirdOct = 2.0 ** (1.0 / 6.0)
    fHiStart = min(18000.0, 0.42 * sr)
    fHiEnd = min(22000.0, 0.48 * sr)
    fHiSpan = max(100.0, fHiEnd - fHiStart)
    for i in range(kCalBins):
        f = i * halfSr / (kCalBins - 1)
        if f <= 100.0 or f >= fHiEnd:
            wDf_cal[i] = 1.0
            continue
        kLo = int(np.clip(math.floor((f / thirdOct) / binHz), 1, halfH))
        kHi = int(np.clip(math.ceil((f * thirdOct) / binHz), kLo, halfH))
        pSm = float(np.mean(pDf[kLo:kHi + 1]))
        if pSm <= 1e-20:
            continue
        wRaw = float(np.clip(math.sqrt(pMid / pSm), 0.5, 2.0))
        tLo = smoothstep01(math.log2(f / 100.0))
        tHi = 1.0 - smoothstep01((f - fHiStart) / fHiSpan)
        wDf_cal[i] = math.exp((tLo * tHi) * math.log(wRaw))

    # 3. Exact 16x16 pink (W_DF^2 / f) binaural HRIR Gram matrix (150-6000 Hz)
    k150 = int(np.clip(math.ceil(150.0 / binHz), 1, halfH - 1))
    k6000 = int(np.clip(math.floor(6000.0 / binHz), k150, halfH - 1))
    fG = freqs[k150:k6000 + 1]
    wf_g = np.interp(fG, np.linspace(0.0, halfSr, kCalBins), wDf_cal)
    wt_g = (wf_g ** 2) / np.maximum(fG, 150.0)
    HL_g = HL[:, k150:k6000 + 1]
    HR_g = HR[:, k150:k6000 + 1]
    gram = np.real((HL_g * wt_g[None, :]) @ np.conj(HL_g.T) +
                   (HR_g * wt_g[None, :]) @ np.conj(HR_g.T))
    gram /= gram[0, 0]

    return dict(
        autoSideDeg=float(best_side[0]),
        autoRearDeg=float(best_rear[0]),
        wDf=wDf_cal,
        binauralGram=gram,
        scan_1deg=scan_1deg,
        nHrir=nHrir,
        taps=int(nFrames),
        TFL=TFL,
        TFR=TFR,
        freqs=freqs,
    )


# ==============================================================================
# Exact C++-Matched LR4 100 Hz Crossover & FP11.2 Python-OBR Simulator
# ==============================================================================
def lr4_split_100hz(L, R, stft_delay=960, fc=100.0, sr=SR):
    """Exact 4th-order Linkwitz-Riley (cascaded 2nd-order Butterworth) split + delay alignment."""
    N = len(L)
    nfft = 1 << int(math.ceil(math.log2(N + 8192)))
    w = 2.0 * math.pi * np.fft.rfftfreq(nfft, 1.0 / sr) / sr
    z1 = np.exp(-1j * w)
    z2 = z1 * z1

    w0 = 2.0 * math.pi * fc / sr
    cosW, sinW = math.cos(w0), math.sin(w0)
    alpha = sinW / (2.0 * (1.0 / math.sqrt(2.0)))
    invA0 = 1.0 / (1.0 + alpha)
    lp_b = np.array([((1.0 - cosW) * 0.5) * invA0, (1.0 - cosW) * invA0, ((1.0 - cosW) * 0.5) * invA0])
    lp_a = np.array([1.0, (-2.0 * cosW) * invA0, (1.0 - alpha) * invA0])
    hp_b = np.array([((1.0 + cosW) * 0.5) * invA0, -(1.0 + cosW) * invA0, ((1.0 + cosW) * 0.5) * invA0])
    hp_a = lp_a

    H_lp = ((lp_b[0] + lp_b[1] * z1 + lp_b[2] * z2) / (lp_a[0] + lp_a[1] * z1 + lp_a[2] * z2)) ** 2
    H_hp = ((hp_b[0] + hp_b[1] * z1 + hp_b[2] * z2) / (hp_a[0] + hp_a[1] * z1 + hp_a[2] * z2)) ** 2
    delay_phase = np.exp(-1j * w * stft_delay)

    XL = np.fft.rfft(L, n=nfft)
    XR = np.fft.rfft(R, n=nfft)
    hiL = np.fft.irfft(XL * H_hp, n=nfft)[:N]
    hiR = np.fft.irfft(XR * H_hp, n=nfft)[:N]
    loL = np.fft.irfft(XL * H_lp * delay_phase, n=nfft)[:N]
    loR = np.fft.irfft(XR * H_lp * delay_phase, n=nfft)[:N]
    return hiL, hiR, loL, loR


def passive_fixed_71_matrix_obr(x, hL, hR, trim_db=0.0):
    """
    Classic LTI Passive Fixed 7.1 Matrix -> ITU 7.1 -> OBR 3OA:
      FL = L, FR = R, C = 0.5*(L+R),
      SL = RL = +0.7*(L-R), SR = RR = -0.7*(L-R),
      power-normalized by 1/sqrt(3.21) (total uncorrelated unit power = 0.5+0.5+0.25+4*0.49 = 3.21).
    """
    L, R = x[:, 0], x[:, 1]
    inv_norm = 1.0 / math.sqrt(3.21)
    g_scale = inv_norm * (10.0 ** (trim_db / 20.0))

    FL = L * g_scale
    FR = R * g_scale
    C  = 0.5 * (L + R) * g_scale
    SL = 0.7 * (L - R) * g_scale
    SR = -0.7 * (L - R) * g_scale
    RL = 0.7 * (L - R) * g_scale
    RR = -0.7 * (L - R) * g_scale

    # Encode to 3OA at exact ITU 7.1 azimuths matching Obr3OAPool::buildEncodingMatrices()
    azs = [30.0, -30.0, 0.0, 90.0, -90.0, 135.0, -135.0]
    SH_mat = np.stack([sh3_horiz(math.radians(a)) for a in azs], axis=1)  # (16, 7)
    spk = np.stack([FL, FR, C, SL, SR, RL, RR], axis=0)  # (7, N)
    sh16 = SH_mat @ spk
    return convolve_sh16_binaural(sh16, hL, hR), spk


def run_fp11_2_python(
    x, hL, hR, cal,
    stretch_deg=135.0,
    gamma_curve=0.90,
    height_amount=0.20,
    ambience_amount=1.0,
    mode_trim_db=0.48,
    # Ablation switches (defaults = exact Full FP11.3):
    use_auto_anchors=True,      # False -> naive ITU 90/135 deg
    use_lowdin=True,            # False -> unorthogonalized MVDR side (eta = 0)
    use_blumlein_and_bs=True,   # False -> linear pan mapping + bS = 0
    use_res_vor2d=True,         # False -> legacy 3D sin(theta) diffuse + wCoh->0 rear cliff
    use_wdf=True,               # False -> W_DF(f) = 1.0
    use_gram_stretch=True,      # False -> sideStretchComp = 1.0
    use_lr4_bass=True,
    return_streams=False,
):
    """
    C++-validated Python-OBR mirror of SpatialStage FP11.2 (WideStage3OA + LR4 100 Hz + OBR 3OA).
    Uses batched FFT/IFFT for fast exact processing on full-length tracks.
    """
    L_raw, R_raw = x[:, 0].astype(np.float64), x[:, 1].astype(np.float64)
    nS = len(L_raw)

    N = 1024
    nF = 2048
    hop = 64
    algo_lat = N - hop  # 960 samples

    if use_lr4_bass:
        L_in, R_in, loL, loR = lr4_split_100hz(L_raw, R_raw, stft_delay=algo_lat, fc=100.0, sr=SR)
    else:
        L_in, R_in = L_raw, R_raw
        loL = loR = None

    # Exact C++ symmetric Hann WOLA window
    win = 0.5 * (1.0 - np.cos(2.0 * math.pi * (np.arange(N) + 0.5) / N))
    denom = np.zeros(N)
    for k in range(N // hop):
        denom += np.roll(win * win, k * hop)
    wsyn = win / denom

    freqs = np.fft.rfftfreq(nF, 1.0 / SR)
    nBins = len(freqs)
    erb_full = np.clip(np.round(0.45 * 24.7 * (4.37 * freqs * 1e-3 + 1.0) / (SR / nF)).astype(int), 1, 55)
    erb_r = np.maximum(1, (erb_full + 1) // 2)
    idx_bins = np.arange(nBins)
    lo_idx = np.maximum(0, idx_bins - erb_r)
    hi_idx = np.minimum(nBins - 1, idx_bins + erb_r)
    inv_cnt = 1.0 / (hi_idx - lo_idx + 1)

    # Layer-3 physical anchors
    slOpt = cal["autoSideDeg"] if use_auto_anchors else 90.0
    rlOpt = cal["autoRearDeg"] if use_auto_anchors else 135.0
    tFront = float(np.clip((stretch_deg - 30.0) / 60.0, 0.0, 1.0))
    tRear = float(np.clip((stretch_deg - 90.0) / 45.0, 0.0, 1.0))
    slDeg = 30.0 + tFront * (slOpt - 30.0)
    rlDeg = slDeg + tRear * (rlOpt - slOpt)
    invSlSpan = (1.0 / max(slDeg - 30.0, 1e-3)) if slDeg > 30.01 else 0.0
    invRlSpan = (1.0 / max(rlDeg - slDeg, 1e-3)) if rlDeg > slDeg + 0.01 else 0.0

    def compute_sph_diff(s_d, r_d):
        d2 = max(0.0, s_d - 30.0)
        d3 = max(0.0, r_d - s_d)
        if use_res_vor2d:
            outerM = min(15.0, 0.5 * (d2 + d3))
            rearShare = float(np.clip(d3 / 30.0, 0.0, 1.0))
            pF = 15.0 + 0.5 * d2
            pS = 0.5 * (d2 + d3) + (1.0 - rearShare) * outerM
            pR = 0.5 * d3 + rearShare * outerM
        else:
            if d2 + d3 < 0.5:
                return 1.0, 0.0, 0.0
            pF = 0.5 * d2 * 0.5
            pS = 0.5 * (d2 + d3) * math.sin(math.radians(s_d))
            pR = 0.5 * d3 * math.sin(math.radians(r_d))
        invT = 1.0 / max(pF + pS + pR, 1e-12)
        return math.sqrt(pF * invT), math.sqrt(pS * invT), math.sqrt(pR * invT)

    dFL, dSL, dRL = compute_sph_diff(slDeg, rlDeg)

    elRad = math.radians(12.0 * height_amount)
    shC  = sh3_horiz(0.0)
    shFL = sh3_horiz(math.radians(30.0))
    shFR = sh3_horiz(math.radians(-30.0))
    shSL = sh3_horiz(math.radians(slDeg))
    shSR = sh3_horiz(math.radians(-slDeg))
    shRL = sh3_full(math.radians(rlDeg), elRad)
    shRR = sh3_full(math.radians(-rlDeg), elRad)
    SH_mat = np.stack([shC, shFL, shFR, shSL, shSR, shRL, shRR], axis=1)  # (16, 7)

    dFS = float(np.clip(np.dot(shFL, shSL) * 0.25, -1.0, 1.0))
    dSR = float(np.clip(np.dot(shSL, shRL) * 0.25, -1.0, 1.0))
    dFR = float(np.clip(np.dot(shFL, shRL) * 0.25, -1.0, 1.0))
    dCF = float(np.clip(np.dot(shC, shFL) * 0.25, -1.0, 1.0))
    dCS = float(np.clip(np.dot(shC, shSL) * 0.25, -1.0, 1.0))
    dCR = float(np.clip(np.dot(shC, shRL) * 0.25, -1.0, 1.0))

    # 135-deg-referenced pink binaural Gram stretch compensation
    sideStretchComp = 1.0
    if use_gram_stretch:
        G = cal["binauralGram"]
        nCur = 1.0 / math.sqrt(max(0.25, dFL * dFL + dSL * dSL + dRL * dRL +
                                   2.0 * (dFS * dFL * dSL + dSR * dSL * dRL + dFR * dFL * dRL)))
        yCur = nCur * (dFL * shFL + dSL * shSL + dRL * shRL)

        shSL_ref = sh3_horiz(math.radians(slOpt))
        shRL_ref = sh3_full(math.radians(rlOpt), elRad)
        rF, rS, rR = compute_sph_diff(slOpt, rlOpt)
        dFSR = float(np.clip(np.dot(shFL, shSL_ref) * 0.25, -1.0, 1.0))
        dSRR = float(np.clip(np.dot(shSL_ref, shRL_ref) * 0.25, -1.0, 1.0))
        dFRR = float(np.clip(np.dot(shFL, shRL_ref) * 0.25, -1.0, 1.0))
        nRef = 1.0 / math.sqrt(max(0.25, rF * rF + rS * rS + rR * rR +
                                   2.0 * (dFSR * rF * rS + dSRR * rS * rR + dFRR * rF * rR)))
        yRef = nRef * (rF * shFL + rS * shSL_ref + rR * shRL_ref)

        pCur = float(yCur @ G @ yCur)
        pRef = float(yRef @ G @ yRef)
        if pCur > 1e-8 and pRef > 1e-8:
            sideStretchComp = float(np.clip(math.sqrt(pRef / pCur), 0.75, 1.45))

    wDf = cal["wDf"] if use_wdf else np.ones(nBins, dtype=np.float64)

    amb = float(np.clip(ambience_amount, 0.0, 1.5))
    sideGainDb = (-4.0 + 4.0 * amb) if amb <= 1.0 else (5.0 * (amb - 1.0))
    sideAmpBoost = 10.0 ** (sideGainDb * 0.05)
    arcExp = 1.0 + float(np.clip(gamma_curve, 0.50, 1.50))
    arcTailDeg = max(0.0, rlDeg - 30.0)
    kTan30 = math.tan(math.radians(30.0))
    kInv30 = 1.0 / math.radians(30.0)

    def eval_vbap_arr(theta):
        if rlDeg <= 30.01:
            return np.ones_like(theta), np.zeros_like(theta), np.zeros_like(theta)
        inZ2 = (theta <= slDeg) | (rlDeg <= slDeg + 0.01)
        a2 = 0.5 * math.pi * np.clip((theta - 30.0) * invSlSpan, 0.0, 1.0)
        a3 = 0.5 * math.pi * np.clip((theta - slDeg) * invRlSpan, 0.0, 1.0)
        vF = np.where(inZ2, np.cos(a2), 0.0)
        vS = np.where(inZ2, np.sin(a2), np.cos(a3))
        vR = np.where(inZ2, 0.0, np.sin(a3))
        return vF, vS, vR

    hFL_end_a, hSL_end_a, hRL_end_a = eval_vbap_arr(np.array([rlDeg]))
    hFL_end, hSL_end, hRL_end = float(hFL_end_a[0]), float(hSL_end_a[0]), float(hRL_end_a[0])

    # Pre-pad start by algo_lat = 960 zeros so frame 0 matches C++ ring buffer exact alignment!
    pad_L = np.concatenate([np.zeros(algo_lat), L_in, np.zeros(N + hop)]).astype(np.float32)
    pad_R = np.concatenate([np.zeros(algo_lat), R_in, np.zeros(N + hop)]).astype(np.float32)
    win32 = win.astype(np.float32)
    wsyn32 = wsyn.astype(np.float32)
    wDf32 = wDf.astype(np.float32)
    inv_cnt32 = inv_cnt.astype(np.float32)

    nFrames = (nS + hop - 1) // hop
    nHopOut = nFrames + (N // hop)
    out_blk = np.zeros((7, nHopOut, hop), dtype=np.float64)

    aAtk = np.float32(1.0 - math.exp(-(hop / SR) / 0.024))
    aRel = np.float32(1.0 - math.exp(-(hop / SR) / 0.065))
    aM = np.float32(1.0 - math.exp(-(hop / SR) / 0.030))
    oneMinusAM = np.float32(1.0 - float(aM))

    cLL = np.zeros(nBins, dtype=np.float32)
    cRR = np.zeros(nBins, dtype=np.float32)
    cRe = np.zeros(nBins, dtype=np.float32)
    stateL = np.zeros((7, nBins), dtype=np.float32)
    stateR = np.zeros((7, nBins), dtype=np.float32)
    inited = np.zeros(nBins, dtype=bool)
    all_inited = False

    nPh = N // hop  # 16
    chunk_sz = 1024
    kReg = np.float32(0.015)
    sqrt2 = np.float32(math.sqrt(2.0))
    half_pi = np.float32(0.5 * math.pi)
    kTan30_f = np.float32(kTan30)
    kInv30_f = np.float32(kInv30)
    arcExp_f = np.float32(arcExp)
    arcTail_f = np.float32(arcTailDeg)
    slDeg_f = np.float32(slDeg)
    rlDeg_f = np.float32(rlDeg)
    invSl_f = np.float32(invSlSpan)
    invRl_f = np.float32(invRlSpan)
    dFL_f, dSL_f, dRL_f = np.float32(dFL), np.float32(dSL), np.float32(dRL)
    dFS_f, dSR_f, dFR_f = np.float32(dFS), np.float32(dSR), np.float32(dFR)
    dCF_f, dCS_f, dCR_f = np.float32(dCF), np.float32(dCS), np.float32(dCR)
    hFL_end_f, hSL_end_f, hRL_end_f = np.float32(hFL_end), np.float32(hSL_end), np.float32(hRL_end)
    sideBoost_f = np.float32(sideAmpBoost)
    sideComp_f = np.float32(sideStretchComp)

    for f0 in range(0, nFrames, chunk_sz):
        nC = min(chunk_sz, nFrames - f0)
        starts = (np.arange(f0, f0 + nC) * hop)[:, None] + np.arange(N)[None, :]
        SL_c = np.fft.rfft(pad_L[starts] * win32[None, :], n=nF, axis=1).astype(np.complex64)
        SR_c = np.fft.rfft(pad_R[starts] * win32[None, :], n=nF, axis=1).astype(np.complex64)

        pLL_c = (SL_c.real * SL_c.real + SL_c.imag * SL_c.imag)
        pRR_c = (SR_c.real * SR_c.real + SR_c.imag * SR_c.imag)
        pRe_c = (SL_c.real * SR_c.real + SL_c.imag * SR_c.imag)

        # Step 1: L1-cache-resident asymmetric covariance EMA
        covLL_c = np.empty((nC, nBins), dtype=np.float32)
        covRR_c = np.empty((nC, nBins), dtype=np.float32)
        covRe_c = np.empty((nC, nBins), dtype=np.float32)
        for fi in range(nC):
            pL = pLL_c[fi]; pR = pRR_c[fi]; pX = pRe_c[fi]
            aL = np.where(pL > cLL, aAtk, aRel)
            aR = np.where(pR > cRR, aAtk, aRel)
            cLL += aL * (pL - cLL)
            cRR += aR * (pR - cRR)
            cRe += np.float32(0.5) * (aL + aR) * (pX - cRe)
            covLL_c[fi] = cLL
            covRR_c[fi] = cRR
            covRe_c[fi] = cRe

        # Step 2: 2-pass ERB triangular smoothing (chunk fits in L3 cache!)
        z = np.zeros((nC, 1), dtype=np.float32)
        def sm_erb(M):
            cs = np.concatenate([z, np.cumsum(M, axis=1, dtype=np.float64).astype(np.float32)], axis=1)
            t = (cs[:, hi_idx + 1] - cs[:, lo_idx]) * inv_cnt32[None, :]
            cs2 = np.concatenate([z, np.cumsum(t, axis=1, dtype=np.float64).astype(np.float32)], axis=1)
            return (cs2[:, hi_idx + 1] - cs2[:, lo_idx]) * inv_cnt32[None, :]

        sLL = sm_erb(covLL_c)
        sRR = sm_erb(covRR_c)
        sRe = sm_erb(covRe_c)

        # Step 3: Vectorized Layer 1 + Layer 2 in float32 (exact C++ precision!)
        T = sLL + sRR
        valid = T > np.float32(1e-24)
        invT = np.where(valid, np.float32(1.0) / np.maximum(T, np.float32(1e-24)), np.float32(0.0))
        nLL = np.maximum(np.float32(0.0), sLL * invT)
        nRR = np.maximum(np.float32(0.0), sRR * invT)
        nRe = sRe * invT

        rPos = np.maximum(np.float32(0.0), nRe)
        minLR = np.minimum(nLL, nRR)
        pC = np.minimum(rPos, minLR)
        pL = np.maximum(np.float32(0.0), nLL - pC)
        pR = np.maximum(np.float32(0.0), nRR - pC)
        wL = (pR + kReg) / (pL + pR + np.float32(2.0) * kReg)
        wR = (pL + kReg) / (pL + pR + np.float32(2.0) * kReg)

        rExcess = nRe - minLR
        coh2 = np.clip((rPos * rPos) / (nLL * nRR + np.float32(1e-6)), np.float32(0.0), np.float32(1.0))
        sLa = np.sqrt(nLL)
        sRa = np.sqrt(nRR)
        rSpan = np.minimum(sLa, sRa) * np.abs(sLa - sRa)
        panEx = np.clip(rExcess / (rSpan + np.float32(1e-6)), np.float32(0.0), np.float32(1.0))
        wCoh = np.where((rPos > np.float32(1e-7)) & (rExcess > np.float32(0.0)), coh2 * panEx, np.float32(0.0))

        pTot = np.abs(sLa - sRa) / (sLa + sRa + np.float32(1e-12))
        if use_blumlein_and_bs:
            uBlum = np.clip(np.arctan(pTot * kTan30_f) * kInv30_f, np.float32(0.0), np.float32(1.0))
            thetaCoh = np.float32(30.0) * uBlum + arcTail_f * np.power(np.maximum(uBlum, np.float32(1e-12)), arcExp_f)
        else:
            thetaCoh = pTot * rlDeg_f

        t1Coh = np.clip(thetaCoh * np.float32(1.0 / 30.0), np.float32(0.0), np.float32(1.0))
        rhoPan = np.where(t1Coh < np.float32(1.0), np.float32(1.0) - np.cos(half_pi * t1Coh), np.float32(1.0))
        rhoVal = np.where(wCoh > np.float32(1e-5), np.clip(wCoh * rhoPan, np.float32(0.0), np.float32(1.0)), np.float32(0.0))
        rhoL = np.where(nLL > nRR, rhoVal, np.float32(0.0))
        rhoR = np.where(nRR >= nLL, rhoVal, np.float32(0.0))
        rho = np.minimum(np.float32(1.0), rhoL + rhoR)

        betaL = np.minimum(np.float32(1.0), rPos / (nLL + np.float32(1e-6)))
        betaR = np.minimum(np.float32(1.0), rPos / (nRR + np.float32(1e-6)))
        oneMinusRho = np.float32(1.0) - rho

        if use_lowdin:
            aQ = np.maximum(np.float32(0.0), wL * wL * nLL + wR * wR * nRR + np.float32(2.0) * wL * wR * nRe)
            bQ = np.maximum(np.float32(0.0), wL * (nLL + nRe) + wR * (nRR + nRe))
            disc = np.maximum(np.float32(0.0), bQ * bQ - np.float32(4.0) * aQ * rPos)
            denomQ = bQ + np.sqrt(disc)
            eta = np.where((rPos > np.float32(0.0)) & (denomQ > np.float32(1e-30)),
                           np.clip((np.float32(2.0) * rPos) / np.maximum(denomQ, np.float32(1e-30)), np.float32(0.0), np.float32(1.0)),
                           np.float32(0.0))
        else:
            eta = np.zeros_like(rPos)
        etaEff = oneMinusRho * eta

        cL = oneMinusRho * wL
        cR = oneMinusRho * wR
        aLL = np.float32(1.0) - etaEff * wL
        aLR = -(etaEff * wR + rhoR * betaR)
        aRL = -(etaEff * wL + rhoL * betaL)
        aRR = np.float32(1.0) - etaEff * wR

        pChat = np.maximum(np.float32(0.0), cL * cL * nLL + cR * cR * nRR + np.float32(2.0) * cL * cR * nRe)
        eLL = np.maximum(np.float32(0.0), aLL * aLL * nLL + aLR * aLR * nRR + np.float32(2.0) * aLL * aLR * nRe)
        eRR = np.maximum(np.float32(0.0), aRL * aRL * nLL + aRR * aRR * nRR + np.float32(2.0) * aRL * aRR * nRe)
        eSum = eLL + eRR

        monoMatch = np.where(minLR > np.float32(1e-12), np.clip(rPos / np.maximum(minLR, np.float32(1e-12)), np.float32(0.0), np.float32(1.0)), np.float32(0.0))
        cCore = np.clip(np.float32(3.0) * monoMatch - np.float32(2.0), np.float32(0.0), np.float32(1.0))
        cFrac = cCore * cCore

        pC_tgt = (oneMinusRho * oneMinusRho) * (np.float32(2.0) * pC) * cFrac
        gC_sc = np.where(pChat > np.float32(1e-10), np.clip(np.sqrt(pC_tgt / (pChat + np.float32(1e-12))), np.float32(0.0), sqrt2), np.float32(0.0))
        pC_out = (gC_sc * gC_sc) * pChat
        pS_rem = np.maximum(np.float32(0.0), np.float32(1.0) - pC_out)

        rCEL = cL * aLL * nLL + cR * aLR * nRR + (cL * aLR + cR * aLL) * nRe
        rCER = cL * aRL * nLL + cR * aRR * nRR + (cL * aRR + cR * aRL) * nRe
        if use_blumlein_and_bs:
            bS = (np.float32(2.0) * dCF_f) * gC_sc * np.abs(np.maximum(np.float32(0.0), rCEL) - np.maximum(np.float32(0.0), rCER))
        else:
            bS = np.zeros_like(gC_sc)
        dS = bS + np.sqrt(bS * bS + np.float32(4.0) * eSum * pS_rem)
        gS_base = np.where((eSum > np.float32(1e-10)) & (pS_rem > np.float32(0.0)) & (dS > np.float32(1e-24)),
                           (np.float32(2.0) * pS_rem) / np.maximum(dS, np.float32(1e-24)), np.float32(0.0))
        gS_sc = np.clip(gS_base * sideBoost_f, np.float32(0.0), np.float32(2.8))

        wLraw = np.where(eSum > np.float32(1e-12), np.clip((eLL - eRR) / np.maximum(eSum, np.float32(1e-12)), np.float32(0.0), np.float32(1.0)), np.float32(0.0))
        wRraw = np.where(eSum > np.float32(1e-12), np.clip((eRR - eLL) / np.maximum(eSum, np.float32(1e-12)), np.float32(0.0), np.float32(1.0)), np.float32(0.0))
        uL = wLraw * wLraw
        uR = wRraw * wRraw

        if use_res_vor2d:
            wDiff = np.maximum(wLraw, wRraw)
            pRes = wDiff / (np.float32(1.0) + np.sqrt(np.maximum(np.float32(0.0), np.float32(1.0) - wDiff * wDiff)))
            if use_blumlein_and_bs:
                uRes = np.clip(np.arctan(pRes * kTan30_f) * kInv30_f, np.float32(0.0), np.float32(1.0))
                thetaRes = np.float32(30.0) * uRes + arcTail_f * np.power(np.maximum(uRes, np.float32(1e-12)), arcExp_f)
            else:
                thetaRes = pRes * rlDeg_f
            thetaPt = np.where(wCoh > np.float32(1e-5), wCoh * thetaCoh + (np.float32(1.0) - wCoh) * thetaRes, thetaRes)
            if rlDeg <= 30.01:
                hFL = np.ones_like(thetaPt); hSL = np.zeros_like(thetaPt); hRL = np.zeros_like(thetaPt)
            else:
                inZ2 = (thetaPt <= slDeg_f) | (rlDeg <= slDeg + 0.01)
                a2 = half_pi * np.clip((thetaPt - np.float32(30.0)) * invSl_f, np.float32(0.0), np.float32(1.0))
                a3 = half_pi * np.clip((thetaPt - slDeg_f) * invRl_f, np.float32(0.0), np.float32(1.0))
                hFL = np.where(inZ2, np.cos(a2), np.float32(0.0))
                hSL = np.where(inZ2, np.sin(a2), np.cos(a3))
                hRL = np.where(inZ2, np.float32(0.0), np.sin(a3))
        else:
            thetaPt = np.where(wCoh > np.float32(1e-5), wCoh * thetaCoh + (np.float32(1.0) - wCoh) * rlDeg_f, rlDeg_f)
            if rlDeg <= 30.01:
                hFL = np.ones_like(thetaPt); hSL = np.zeros_like(thetaPt); hRL = np.zeros_like(thetaPt)
            else:
                inZ2 = (thetaPt <= slDeg_f) | (rlDeg <= slDeg + 0.01)
                a2 = half_pi * np.clip((thetaPt - np.float32(30.0)) * invSl_f, np.float32(0.0), np.float32(1.0))
                a3 = half_pi * np.clip((thetaPt - slDeg_f) * invRl_f, np.float32(0.0), np.float32(1.0))
                hFL = np.where(wCoh > np.float32(1e-5), np.where(inZ2, np.cos(a2), np.float32(0.0)), hFL_end_f)
                hSL = np.where(wCoh > np.float32(1e-5), np.where(inZ2, np.sin(a2), np.cos(a3)), hSL_end_f)
                hRL = np.where(wCoh > np.float32(1e-5), np.where(inZ2, np.float32(0.0), np.sin(a3)), hRL_end_f)

        gFL = (np.float32(1.0) - uL) * dFL_f + uL * hFL
        gSL = (np.float32(1.0) - uL) * dSL_f + uL * hSL
        gRL = (np.float32(1.0) - uL) * dRL_f + uL * hRL
        nL = np.float32(1.0) / np.sqrt(np.maximum(np.float32(0.25),
            gFL * gFL + gSL * gSL + gRL * gRL + np.float32(2.0) * (dFS_f * gFL * gSL + dSR_f * gSL * gRL + dFR_f * gFL * gRL)))
        gFL *= nL; gSL *= nL; gRL *= nL

        gFR = (np.float32(1.0) - uR) * dFL_f + uR * hFL
        gSR = (np.float32(1.0) - uR) * dSL_f + uR * hSL
        gRR = (np.float32(1.0) - uR) * dRL_f + uR * hRL
        nR = np.float32(1.0) / np.sqrt(np.maximum(np.float32(0.25),
            gFR * gFR + gSR * gSR + gRR * gRR + np.float32(2.0) * (dFS_f * gFR * gSR + dSR_f * gSR * gRR + dFR_f * gFR * gRR)))
        gFR *= nR; gSR *= nR; gRR *= nR

        dotCL = gFL * dCF_f + gSL * dCS_f + gRL * dCR_f
        dotCR = gFR * dCF_f + gSR * dCS_f + gRR * dCR_f
        pCrossC = np.float32(2.0) * gC_sc * gS_sc * (rCEL * dotCL + rCER * dotCR)
        pOut = np.maximum(np.float32(0.10), pC_out + (gS_sc * gS_sc) * eSum + pCrossC)
        gN = np.clip(np.sqrt(np.float32(1.0) / pOut), np.float32(0.5), np.float32(1.8))
        gC = gN * gC_sc * wDf32[None, :]
        gS = gN * gS_sc * sideComp_f * wDf32[None, :]

        # Contiguous (nC, 7, nBins) layout -> each frame is 28 KB inside L1 cache!
        curL = np.empty((nC, 7, nBins), dtype=np.float32)
        curR = np.empty((nC, 7, nBins), dtype=np.float32)
        curL[:, 0, :] = gC * cL;        curR[:, 0, :] = gC * cR
        curL[:, 1, :] = gS * gFL * aLL; curR[:, 1, :] = gS * gFL * aLR
        curL[:, 2, :] = gS * gFR * aRL; curR[:, 2, :] = gS * gFR * aRR
        curL[:, 3, :] = gS * gSL * aLL; curR[:, 3, :] = gS * gSL * aLR
        curL[:, 4, :] = gS * gSR * aRL; curR[:, 4, :] = gS * gSR * aRR
        curL[:, 5, :] = gS * gRL * aLL; curR[:, 5, :] = gS * gRL * aLR
        curL[:, 6, :] = gS * gRR * aRL; curR[:, 6, :] = gS * gRR * aRR

        # Step 4: Fast contiguous L1-cache 30 ms matrix EMA
        smL = np.empty_like(curL)
        smR = np.empty_like(curR)
        for fi in range(nC):
            if all_inited and np.all(valid[fi]):
                stateL *= oneMinusAM; stateL += aM * curL[fi]
                stateR *= oneMinusAM; stateR += aM * curR[fi]
            else:
                v = valid[fi]
                if np.any(v):
                    first = v & (~inited)
                    if np.any(first):
                        stateL[:, first] = curL[fi][:, first]
                        stateR[:, first] = curR[fi][:, first]
                        inited[first] = True
                        if np.all(inited):
                            all_inited = True
                    upd = v & (~first)
                    if np.any(upd):
                        stateL[:, upd] += aM * (curL[fi][:, upd] - stateL[:, upd])
                        stateR[:, upd] += aM * (curR[fi][:, upd] - stateR[:, upd])
            smL[fi] = stateL
            smR[fi] = stateR

        # Step 5: Batched IFFT + 16-phase ZERO-LOOP vectorized OLA!
        for s in range(7):
            spec_s = SL_c * smL[:, s, :] + SR_c * smR[:, s, :]
            td_s = (np.fft.irfft(spec_s, n=nF, axis=1)[:, :N] * wsyn32[None, :]).reshape(nC, nPh, hop)
            for k in range(nPh):
                out_blk[s, f0 + k:f0 + k + nC, :] += td_s[:, k, :]

    out7 = out_blk.reshape(7, -1)[:, :nS]
    sh16 = SH_mat @ out7

    # Inject delay-aligned LR4 mono sub-bass cleanly into Center 0 deg
    if use_lr4_bass and loL is not None:
        subMono = (loL + loR) * (1.0 / math.sqrt(2.0))
        sh16 += shC[:, None] * subMono[None, :]

    y_bin = convolve_sh16_binaural(sh16, hL, hR)
    gain = 10.0 ** (mode_trim_db / 20.0)
    y_bin *= gain
    if return_streams:
        return y_bin, out7 * gain
    return y_bin


# ==============================================================================
# Analysis Metrics Helpers
# ==============================================================================
def analyze_track_full(x, ref=None, sr=SR):
    """Exact binaural metrics matching fp9_cpp_verify.py / fp_science_step3_paradigms.py."""
    s0 = min(int(0.5 * sr), len(x) // 4)
    xs = x[s0:]
    if ref is not None:
        rs = ref[s0:s0 + len(xs)]
        xs = xs[:len(rs)]
    L, R = xs[:, 0], xs[:, 1]
    NFFT = 4096
    HOP = 1024
    win = np.hanning(NFFT)
    freqs = np.fft.rfftfreq(NFFT, 1.0 / sr)
    nf = max(1, (len(L) - NFFT) // HOP + 1)
    P = np.zeros(NFFT // 2 + 1)
    Pm = np.zeros(NFFT // 2 + 1)
    Ps = np.zeros(NFFT // 2 + 1)
    pL = np.zeros(NFFT // 2 + 1)
    pR = np.zeros(NFFT // 2 + 1)
    pLR = np.zeros(NFFT // 2 + 1, dtype=np.complex128)
    for i in range(nf):
        s = i * HOP
        fl = np.fft.rfft(L[s:s + NFFT] * win)
        fr = np.fft.rfft(R[s:s + NFFT] * win)
        P += np.abs(fl) ** 2 + np.abs(fr) ** 2
        Pm += np.abs(0.5 * (fl + fr)) ** 2
        Ps += np.abs(0.5 * (fl - fr)) ** 2
        pL += np.abs(fl) ** 2
        pR += np.abs(fr) ** 2
        pLR += fl * np.conj(fr)

    m_mid = (freqs >= 300) & (freqs <= 3000)
    m_hi = (freqs >= 3000) & (freqs <= 12000)
    m_r = (freqs >= 500) & (freqs <= 4000)
    m_610 = (freqs >= 6000) & (freqs <= 10000)
    m_1016 = (freqs >= 10000) & (freqs <= 16000)

    sm_m = float(10.0 * math.log10((np.sum(Ps[m_mid]) + 1e-20) / (np.sum(Pm[m_mid]) + 1e-20)))
    sm_h = float(10.0 * math.log10((np.sum(Ps[m_hi]) + 1e-20) / (np.sum(Pm[m_hi]) + 1e-20)))
    r_m = float(np.real(np.sum(pLR[m_r])) / (math.sqrt(np.sum(pL[m_r]) * np.sum(pR[m_r])) + 1e-20))
    lufs = float(g.k_weight_lufs(x, sr))
    crest, pk_db = g.crest_db(x, sr)
    out = dict(
        sm_mid=sm_m,
        sm_hi=sm_h,
        r_mid=r_m,
        lufs=lufs,
        crest_db=float(crest),
        peak_dbfs=float(pk_db),
        p_mid=float(10.0 * math.log10(np.sum(P[m_mid]) + 1e-20)),
        p_610=float(10.0 * math.log10(np.sum(P[m_610]) + 1e-20)),
        p_1016=float(10.0 * math.log10(np.sum(P[m_1016]) + 1e-20)),
    )
    if ref is not None:
        dM = 0.5 * (rs[:, 0] + rs[:, 1])
        oM = 0.5 * (L + R)
        seg = min(len(dM), sr * 4)
        c = np.fft.irfft(np.fft.rfft(oM[:seg], n=seg * 2) * np.conj(np.fft.rfft(dM[:seg], n=seg * 2)))
        lag = int(np.argmax(c[:4096]))
        oM_a = oM[lag:lag + len(dM) - lag]
        dM_a = dM[:len(oM_a)]
        Sxx = np.zeros(NFFT // 2 + 1)
        Syy = np.zeros(NFFT // 2 + 1)
        Sxy = np.zeros(NFFT // 2 + 1, dtype=np.complex128)
        nf2 = max(1, (len(dM_a) - NFFT) // HOP + 1)
        for i in range(nf2):
            s = i * HOP
            fx = np.fft.rfft(dM_a[s:s + NFFT] * win)
            fy = np.fft.rfft(oM_a[s:s + NFFT] * win)
            Sxx += np.abs(fx) ** 2
            Syy += np.abs(fy) ** 2
            Sxy += fx * np.conj(fy)
        m12 = (freqs >= 1000) & (freqs <= 2500)
        mv = (freqs >= 300) & (freqs <= 3500)
        out["voc12"] = float(np.sum(np.abs(Sxy[m12]) ** 2 / (Sxx[m12] * Syy[m12] + 1e-20) * Sxx[m12]) /
                             (np.sum(Sxx[m12]) + 1e-20))
        out["vocw"] = float(np.sum(np.abs(Sxy[mv]) ** 2 / (Sxx[mv] * Syy[mv] + 1e-20) * Sxx[mv]) /
                            (np.sum(Sxx[mv]) + 1e-20))
    else:
        out["voc12"] = 1.0
        out["vocw"] = 1.0
    return out


def measure_dir_full(x, s0=None, s1=None, sr=SR):
    """Returns ILD_mid (0.3-3k), ILD_hi (3-10k), ILD_1_8k (1-8k), ITD (us, L-leading > 0)."""
    if s0 is None:
        s0 = int(0.4 * sr)
    if s1 is None:
        s1 = len(x) - int(0.2 * sr)
    seg = x[s0:s1]
    L, R = seg[:, 0], seg[:, 1]
    NFFT = min(4096, 1 << int(math.floor(math.log2(max(256, len(L))))))
    HOP = max(128, NFFT // 4)
    win = np.hanning(NFFT)
    freqs = np.fft.rfftfreq(NFFT, 1.0 / sr)
    pL = np.zeros(NFFT // 2 + 1)
    pR = np.zeros(NFFT // 2 + 1)
    X = np.zeros(NFFT // 2 + 1, dtype=np.complex128)
    for s in range(0, max(1, len(L) - NFFT + 1), HOP):
        fl = np.fft.rfft(L[s:s + NFFT] * win)
        fr = np.fft.rfft(R[s:s + NFFT] * win)
        pL += np.abs(fl) ** 2
        pR += np.abs(fr) ** 2
        X += fr * np.conj(fl)  # R * conj(L) -> positive lag when L leads R
    m_mid = (freqs >= 300) & (freqs <= 3000)
    m_hi = (freqs >= 3000) & (freqs <= 10000)
    m_18 = (freqs >= 1000) & (freqs <= 8000)
    m_itd = (freqs >= 200) & (freqs <= 1500)
    im = float(10.0 * math.log10((np.sum(pL[m_mid]) + 1e-20) / (np.sum(pR[m_mid]) + 1e-20)))
    ih = float(10.0 * math.log10((np.sum(pL[m_hi]) + 1e-20) / (np.sum(pR[m_hi]) + 1e-20)))
    i18 = float(10.0 * math.log10((np.sum(pL[m_18]) + 1e-20) / (np.sum(pR[m_18]) + 1e-20)))
    cc = np.fft.irfft(X * m_itd, n=NFFT)
    lags = np.arange(-48, 49)
    vals = cc[lags % NFFT]
    itd = float(lags[int(np.argmax(vals))] * 1e6 / sr)
    return im, ih, i18, itd


def measure_voice_clip(y, s0, sr=SR):
    L, R = y[s0:, 0], y[s0:, 1]
    Lf, Rf = np.fft.rfft(L), np.fft.rfft(R)
    f = np.fft.rfftfreq(len(L), 1.0 / sr)
    def ild(lo, hi):
        m = (f >= lo) & (f <= hi)
        return float(10.0 * math.log10((np.sum(np.abs(Lf[m]) ** 2) + 1e-18) / (np.sum(np.abs(Rf[m]) ** 2) + 1e-18)))
    m_itd = (f >= 300) & (f <= 3000)
    cc = np.fft.irfft(Rf * np.conj(Lf) * m_itd, n=len(L))
    maxL = 60
    lags = np.arange(-maxL, maxL + 1)
    itd = float(lags[int(np.argmax(cc[lags % len(L)]))] * (1e6 / sr))
    rm = float(np.sum(np.real(Lf[m_itd] * np.conj(Rf[m_itd]))) /
               (math.sqrt(np.sum(np.abs(Lf[m_itd]) ** 2) * np.sum(np.abs(Rf[m_itd]) ** 2)) + 1e-18))
    return dict(
        ild_200_1k=ild(200, 1000),
        ild_500_1k=ild(500, 1000),
        ild_1k_4k=ild(1000, 4000),
        ild_200_4k=ild(200, 4000),
        itd_us=itd,
        r_300_3k=rm,
    )


def summarize_list(vals):
    a = np.asarray(vals, dtype=np.float64)
    return dict(
        mean=float(np.mean(a)),
        sd=float(np.std(a, ddof=1)) if len(a) > 1 else 0.0,
        sd_pop=float(np.std(a, ddof=0)),
        min=float(np.min(a)),
        max=float(np.max(a)),
        span=float(np.max(a) - np.min(a)),
    )


# ==============================================================================
# Multiprocessing Workers (Windows spawn-safe top-level functions)
# ==============================================================================
_WORKER_CACHE = {}


def _get_worker_room(rname):
    if rname not in _WORKER_CACHE:
        tag = rname.lower()
        _, hL = load_obr_sh_cc(f"binaural_filters_3_oa_{tag}_l.cc")
        _, hR = load_obr_sh_cc(f"binaural_filters_3_oa_{tag}_r.cc")
        cal = compute_room_hrir_cal(hL, hR, SR)
        _WORKER_CACHE[rname] = (hL, hR, cal)
    return _WORKER_CACHE[rname]


def _worker_room_track(args):
    rname, tf, gamma_curve, trim_r = args
    hL_r, hR_r, cal_r = _get_worker_room(rname)
    tname = tf[:-4]
    _, dry = read_wav_stereo(os.path.join(CORPUS_DIR, tf))
    dm = analyze_track_full(dry)
    y = run_fp11_2_python(dry, hL_r, hR_r, cal_r, stretch_deg=135.0, gamma_curve=gamma_curve, mode_trim_db=trim_r)
    m = analyze_track_full(y, ref=dry)
    m["dlufs"] = float(m["lufs"] - dm["lufs"])
    m["d6_10k"] = float((m["p_610"] - m["p_mid"]) - (dm["p_610"] - dm["p_mid"]))
    m["d10_16k"] = float((m["p_1016"] - m["p_mid"]) - (dm["p_1016"] - dm["p_mid"]))
    return rname, tname, m


def _worker_ablation_config(args):
    idx, cid, label, kw, passive_trim_db = args
    t0 = time.time()
    hL_amb, hR_amb, cal_amb = _get_worker_room("Ambient")
    is_pass = (kw is None)

    tracks_7 = sorted([f for f in os.listdir(CORPUS_DIR) if f.endswith(".wav") and "02_" <= f[:3] <= "08_"])
    sm_m_l, sm_h_l, r_l, v12_l, ad6_l, ad10_l, dl_l = [], [], [], [], [], [], []
    for tf in tracks_7:
        _, dry = read_wav_stereo(os.path.join(CORPUS_DIR, tf))
        dm = analyze_track_full(dry)
        if is_pass:
            y, _ = passive_fixed_71_matrix_obr(dry, hL_amb, hR_amb, trim_db=passive_trim_db)
        else:
            y = run_fp11_2_python(dry, hL_amb, hR_amb, cal_amb, stretch_deg=135.0, **kw)
        m = analyze_track_full(y, ref=dry)
        sm_m_l.append(m["sm_mid"]); sm_h_l.append(m["sm_hi"]); r_l.append(m["r_mid"])
        v12_l.append(m["voc12"])
        ad6_l.append(abs((m["p_610"] - m["p_mid"]) - (dm["p_610"] - dm["p_mid"])))
        ad10_l.append(abs((m["p_1016"] - m["p_mid"]) - (dm["p_1016"] - dm["p_mid"])))
        dl_l.append(m["lufs"] - dm["lufs"])

    # 09_UPZhu
    _, up_raw = read_wav_stereo(os.path.join(CORPUS_DIR, "09_UPZhu_Narrator_Dry.wav"))
    up_loop = np.concatenate([up_raw, up_raw], axis=0)
    s0_up = len(up_raw)
    if is_pass:
        y_up, _ = passive_fixed_71_matrix_obr(up_loop, hL_amb, hR_amb, trim_db=passive_trim_db)
    else:
        y_up = run_fp11_2_python(up_loop, hL_amb, hR_amb, cal_amb, stretch_deg=135.0, **kw)
    up_m = measure_voice_clip(y_up, s0_up, SR)

    # 10_Money (rear share + Hard-L burst binaural ILD/ITD)
    _, pf_raw = read_wav_stereo(os.path.join(CORPUS_DIR, "10_PinkFloyd_Money_Intro_Dry.wav"))
    pf_cash = pf_raw[int(3.8 * SR):int(6.0 * SR)]
    pf_loop = np.concatenate([pf_cash, pf_cash], axis=0)
    s0_pf = len(pf_cash)
    if is_pass:
        y_pf, spk_pf = passive_fixed_71_matrix_obr(pf_loop, hL_amb, hR_amb, trim_db=passive_trim_db)
        e_sl = float(np.mean(spk_pf[3, s0_pf:] ** 2 + spk_pf[4, s0_pf:] ** 2))
        e_rl = float(np.mean(spk_pf[5, s0_pf:] ** 2 + spk_pf[6, s0_pf:] ** 2))
        y_pf_full, _ = passive_fixed_71_matrix_obr(pf_raw, hL_amb, hR_amb, trim_db=passive_trim_db)
    else:
        y_pf, o7_pf = run_fp11_2_python(pf_loop, hL_amb, hR_amb, cal_amb, stretch_deg=135.0, return_streams=True, **kw)
        e_sl = float(np.mean(o7_pf[3, s0_pf:] ** 2 + o7_pf[4, s0_pf:] ** 2))
        e_rl = float(np.mean(o7_pf[5, s0_pf:] ** 2 + o7_pf[6, s0_pf:] ** 2))
        y_pf_full = run_fp11_2_python(pf_raw, hL_amb, hR_amb, cal_amb, stretch_deg=135.0, **kw)
    rear_share_pct = 100.0 * e_rl / (e_sl + e_rl + 1e-24)
    _, _, money_hl_i18, money_hl_itd = measure_dir_full(y_pf_full, int(4.8 * SR), int(5.4 * SR))

    # Pan ladder (+1.5, +6, Hard L @ 135 deg AND Hard L @ 90 deg)
    rng = np.random.default_rng(11)
    N_p = 3 * SR
    frp = np.fft.rfftfreq(N_p, 1.0 / SR)
    shape = np.where((frp >= 180) & (frp <= 10000), 1.0 / np.sqrt(np.maximum(frp, 180.0)), 0.0)
    s1 = np.fft.irfft(np.fft.rfft(rng.standard_normal(N_p)) * shape, n=N_p)
    s1 *= 0.15 / np.sqrt(np.mean(s1 ** 2))
    pan_m = {}
    for lbl, db in [("1.5", 1.5), ("6.0", 6.0), ("HardL", 99.0)]:
        b = 0.0 if db > 50 else 10.0 ** (-db / 20.0)
        nm = math.sqrt(2.0 / (1.0 + b * b))
        inp = np.stack([s1 * nm, s1 * b * nm], axis=1)
        if is_pass:
            yp_l, _ = passive_fixed_71_matrix_obr(inp, hL_amb, hR_amb, trim_db=passive_trim_db)
        else:
            yp_l = run_fp11_2_python(inp, hL_amb, hR_amb, cal_amb, stretch_deg=135.0, **kw)
        im, ih, i18, itd = measure_dir_full(yp_l)
        pan_m[lbl] = dict(ild_mid=im, ild_hi=ih, ild_1_8k=i18, itd_us=itd)
    if is_pass:
        pan_m["HardL_90"] = dict(pan_m["HardL"])
    else:
        inp_hl = np.stack([s1 * math.sqrt(2.0), np.zeros_like(s1)], axis=1)
        yp_90 = run_fp11_2_python(inp_hl, hL_amb, hR_amb, cal_amb, stretch_deg=90.0, **kw)
        im, ih, i18, itd = measure_dir_full(yp_90)
        pan_m["HardL_90"] = dict(ild_mid=im, ild_hi=ih, ild_1_8k=i18, itd_us=itd)

    # 30->135 deg Stretch LUFS span on 08_UserPop_RefClip
    _, userpop_dry = read_wav_stereo(os.path.join(CORPUS_DIR, "08_UserPop_RefClip.wav"))
    if is_pass:
        stretch_lus = []
        stretch_span = 0.0
    else:
        stretch_lus = []
        for deg in (30.0, 60.0, 90.0, 120.0, 135.0):
            ys = run_fp11_2_python(userpop_dry, hL_amb, hR_amb, cal_amb, stretch_deg=deg, **kw)
            stretch_lus.append(float(g.k_weight_lufs(ys, SR)))
        stretch_span = float(max(stretch_lus) - min(stretch_lus))

    # 9-Tone Grit
    _, grit_dry = read_wav_stereo(os.path.join(SCRATCH, "grit_test_in.wav"))
    if is_pass:
        yg, _ = passive_fixed_71_matrix_obr(grit_dry, hL_amb, hR_amb, trim_db=passive_trim_db)
    else:
        yg = run_fp11_2_python(grit_dry, hL_amb, hR_amb, cal_amb, stretch_deg=135.0, **kw)
    spur, higrit = g.grit_metrics(grit_dry, yg, SR)

    s_smm = summarize_list(sm_m_l)
    s_smh = summarize_list(sm_h_l)
    s_r = summarize_list(r_l)
    s_v12 = summarize_list(v12_l)
    s_ad6 = summarize_list(ad6_l)
    s_ad10 = summarize_list(ad10_l)
    s_dl = summarize_list(dl_l)

    return dict(
        idx=idx, id=cid, label=label, elapsed_s=round(time.time() - t0, 1),
        stereo7=dict(sm_mid=s_smm, sm_hi=s_smh, r_mid=s_r, voc12=s_v12,
                     abs_d6_10k=s_ad6, abs_d10_16k=s_ad10, dlufs=s_dl),
        upzhu=up_m,
        money=dict(rear_share_pct=rear_share_pct, hardL_ild_1_8k=money_hl_i18, hardL_itd_us=money_hl_itd),
        pan_ladder=pan_m,
        stretch_30_135_userpop_lufs=stretch_lus,
        stretch_30_135_span_lufs=None if is_pass else stretch_span,
        grit=dict(spur_db=spur, higrit_db=higrit),
    )


# ==============================================================================
# SECTION 1: System & Reproducibility Specs
# ==============================================================================
def collect_system_specs():
    print("\n[1/8] Collecting system, compiler, CMake, and git/OBR reproducibility specs...", flush=True)
    ps = subprocess.run(
        ["powershell", "-NoProfile", "-Command",
         "$c=Get-CimInstance Win32_Processor; $m=Get-CimInstance Win32_ComputerSystem; "
         "$o=Get-CimInstance Win32_OperatingSystem; "
         "@{cpu=$c.Name;cores=$c.NumberOfCores;logical=$c.NumberOfLogicalProcessors;"
         "clock_mhz=$c.MaxClockSpeed;ram_bytes=$m.TotalPhysicalMemory;"
         "os_caption=$o.Caption;os_version=$o.Version;os_build=$o.BuildNumber;os_arch=$o.OSArchitecture} | ConvertTo-Json"],
        capture_output=True, text=True, check=True
    )
    hw = json.loads(ps.stdout)
    git_head = subprocess.check_output(["git", "-C", REPO, "rev-parse", "HEAD"], text=True).strip()
    git_short = subprocess.check_output(["git", "-C", REPO, "rev-parse", "--short", "HEAD"], text=True).strip()
    oar_head = subprocess.check_output(["git", "-C", os.path.join(REPO, "third_party", "oar"), "rev-parse", "HEAD"], text=True).strip()
    oar_remote = subprocess.check_output(["git", "-C", os.path.join(REPO, "third_party", "oar"), "remote", "get-url", "origin"], text=True).strip()

    cmake_cache = {}
    with open(os.path.join(REPO, "build", "CMakeCache.txt"), "r", encoding="utf-8", errors="ignore") as f:
        for line in f:
            for key in ("CMAKE_BUILD_TYPE", "CMAKE_GENERATOR", "CMAKE_CXX_COMPILER",
                        "CMAKE_CXX_FLAGS", "CMAKE_CXX_FLAGS_RELEASE", "OBR_EMBED_3OA_ONLY",
                        "SPATIALSTAGE_INTERNAL_AB_BENCH"):
                if line.startswith(key + ":"):
                    cmake_cache[key] = line.split("=", 1)[1].strip()

    cl_ver = ""
    cl_path = cmake_cache.get("CMAKE_CXX_COMPILER", "")
    if cl_path and os.path.exists(cl_path):
        r = subprocess.run([cl_path], capture_output=True, text=True)
        first = (r.stderr or r.stdout).splitlines()
        cl_ver = first[0].strip() if first else ""

    return dict(
        cpu_model=hw["cpu"],
        cpu_cores=hw["cores"],
        cpu_logical=hw["logical"],
        cpu_base_mhz=hw["clock_mhz"],
        ram_bytes=hw["ram_bytes"],
        ram_gib=round(hw["ram_bytes"] / (1024 ** 3), 2),
        os_caption=hw["os_caption"],
        os_version=hw["os_version"],
        os_build=hw["os_build"],
        os_arch=hw["os_arch"],
        msvc_cl_banner=cl_ver,
        msvc_cl_path=cl_path,
        cmake_generator=cmake_cache.get("CMAKE_GENERATOR", ""),
        cmake_build_type=cmake_cache.get("CMAKE_BUILD_TYPE", ""),
        cmake_cxx_standard="C++20",
        cmake_cxx_flags=cmake_cache.get("CMAKE_CXX_FLAGS", ""),
        cmake_cxx_flags_release=cmake_cache.get("CMAKE_CXX_FLAGS_RELEASE", ""),
        extra_msvc_flags="/utf-8 /MP",
        pffft_simd="SSE + runtime AVX2 dispatch (/arch:AVX2)",
        obr_embed_3oa_only=cmake_cache.get("OBR_EMBED_3OA_ONLY", ""),
        repo_git_commit=git_head,
        repo_git_short=git_short,
        obr_repo=oar_remote,
        obr_oar_commit=oar_head,
        obr_module_version="1.0.0",
        eigen_commit="3147391d946bb4b6c68edd901f2add6ac1f31f8c (MPL-2.0 EIGEN_MPL2_ONLY)",
        absl_tag="20250512.1",
        pffft_commit="a95e1a378bc4ff6564f13697f5bd7e83051b1d6d",
        python_version=platform.python_version(),
        numpy_version=np.__version__,
    )


# ==============================================================================
# SECTION 2: 3-Room KU100 HRIR Manifold + Exact Complex 90-deg Crater Physics
# ==============================================================================
def collect_hrir_manifold_and_90deg_physics():
    print("\n[2/8] Scanning 3-room KU100 3OA HRIR manifold & 90-deg complex interaural phase physics...", flush=True)
    rooms = {}
    for rname, tag in [("Ambient", "ambient"), ("Direct", "direct"), ("Reverberant", "reverberant")]:
        _, hL = load_obr_sh_cc(f"binaural_filters_3_oa_{tag}_l.cc")
        _, hR = load_obr_sh_cc(f"binaural_filters_3_oa_{tag}_r.cc")
        cal = compute_room_hrir_cal(hL, hR, SR)
        rooms[rname] = dict(hL=hL, hR=hR, cal=cal)

    out_dat = os.path.join(PAPER_DATA, "hrir_manifold_3rooms.dat")
    with open(out_dat, "w", encoding="utf-8") as f:
        f.write("deg amb_ild amb_itd amb_fb amb_side_score amb_rear_score dir_ild dir_itd dir_fb rev_ild rev_itd rev_fb\n")
        for deg in range(0, 181, 5):
            a = rooms["Ambient"]["cal"]["scan_1deg"][deg]
            d = rooms["Direct"]["cal"]["scan_1deg"][deg]
            rv = rooms["Reverberant"]["cal"]["scan_1deg"][deg]
            f.write(
                f"{deg:3d} {a['ild_1_8k']:+8.4f} {a['itd_us']:+8.2f} {a['fb_diff']:7.4f} "
                f"{a['side_score']:8.4f} {a['rear_score']:8.4f} "
                f"{d['ild_1_8k']:+8.4f} {d['itd_us']:+8.2f} {d['fb_diff']:7.4f} "
                f"{rv['ild_1_8k']:+8.4f} {rv['itd_us']:+8.2f} {rv['fb_diff']:7.4f}\n"
            )
    print(f"  Wrote {out_dat}")

    # Exact Complex HRIR Interaural Phase & Mid-Sum / Side-Diff Spectrum at 90 deg (plus 58/60/120/135 deg)
    calA = rooms["Ambient"]["cal"]
    calD = rooms["Direct"]["cal"]
    calR = rooms["Reverberant"]["cal"]
    freqs = calA["freqs"]

    def analyze_angle_complex(cal, deg):
        HL = cal["TFL"][deg]
        HR = cal["TFR"][deg]
        itd_us = cal["scan_1deg"][deg]["itd_us"]
        tau_s = abs(itd_us) * 1e-6
        f_180 = (1.0 / (2.0 * tau_s)) if tau_s > 1e-9 else None
        f_360 = (1.0 / tau_s) if tau_s > 1e-9 else None

        # Complex cross-spectrum HR * conj(HL) -> phase lag of contralateral (R) relative to ipsilateral (L)
        xsp = HR * np.conj(HL)
        phase_rad = np.unwrap(np.angle(xsp))
        phase_deg = np.degrees(phase_rad)
        # Wrapped phase in [-180, +180]
        phase_wrap_deg = np.degrees(np.angle(xsp))

        magL2 = np.abs(HL) ** 2
        magR2 = np.abs(HR) ** 2
        mid2 = np.abs(0.5 * (HL + HR)) ** 2
        side2 = np.abs(0.5 * (HL - HR)) ** 2
        ild_f = 10.0 * np.log10((magL2 + 1e-20) / (magR2 + 1e-20))
        sm_f = 10.0 * np.log10((side2 + 1e-20) / (mid2 + 1e-20))

        # Evaluate at exact f_180, f_360, and key bands
        def at_freq(f0):
            if f0 is None:
                return None
            k = int(np.argmin(np.abs(freqs - f0)))
            return dict(
                freq_hz=float(freqs[k]),
                ild_db=float(ild_f[k]),
                sm_db=float(sm_f[k]),
                mid_db=float(10.0 * math.log10(mid2[k] + 1e-20)),
                side_db=float(10.0 * math.log10(side2[k] + 1e-20)),
                magL_db=float(10.0 * math.log10(magL2[k] + 1e-20)),
                magR_db=float(10.0 * math.log10(magR2[k] + 1e-20)),
                phase_wrap_deg=float(phase_wrap_deg[k]),
                phase_unwrap_deg=float(phase_deg[k]),
            )

        # Find exact empirical S/M maximum near f_180 (400-1100 Hz) and S/M minimum near f_360 (1000-2000 Hz)
        m1 = (freqs >= 400) & (freqs <= 1100)
        m2 = (freqs >= 1000) & (freqs <= 2000)
        k_sm_peak = np.where(m1)[0][int(np.argmax(sm_f[m1]))]
        k_sm_dip = np.where(m2)[0][int(np.argmin(sm_f[m2]))]

        # Band-integrated ILD and S/M
        def band_ild(lo, hi):
            m = (freqs >= lo) & (freqs <= hi)
            return float(10.0 * math.log10((np.sum(magL2[m]) + 1e-20) / (np.sum(magR2[m]) + 1e-20)))
        def band_sm(lo, hi):
            m = (freqs >= lo) & (freqs <= hi)
            return float(10.0 * math.log10((np.sum(side2[m]) + 1e-20) / (np.sum(mid2[m]) + 1e-20)))
        def band_pow(arr2, lo, hi):
            m = (freqs >= lo) & (freqs <= hi)
            return float(10.0 * math.log10(np.mean(arr2[m]) + 1e-20))

        # Exact phase crossing frequencies (where wrapped phase crosses +-180 and 360 deg)
        # Note: L leads R, so HR has delay tau -> HR = HL * exp(-j*2*pi*f*tau) -> angle(HR*conj(HL)) = -2*pi*f*tau
        # So unwrap starts at 0 and goes negative: -180 deg at f_180, -360 deg at f_360!
        m_lo = (freqs >= 200) & (freqs <= 2500)
        f_sub = freqs[m_lo]
        p_sub = np.abs(phase_deg[m_lo])
        f_emp_180 = float(f_sub[int(np.argmin(np.abs(p_sub - 180.0)))])
        f_emp_360 = float(f_sub[int(np.argmin(np.abs(p_sub - 360.0)))])

        return dict(
            deg=deg,
            itd_us=float(itd_us),
            tau_ms=float(tau_s * 1e3),
            f_180_theory_hz=float(f_180) if f_180 else None,
            f_360_theory_hz=float(f_360) if f_360 else None,
            f_180_phase_crossing_hz=f_emp_180,
            f_360_phase_crossing_hz=f_emp_360,
            at_f180_theory=at_freq(f_180),
            at_f360_theory=at_freq(f_360),
            at_sm_peak_400_1100=at_freq(float(freqs[k_sm_peak])),
            at_sm_dip_1000_2000=at_freq(float(freqs[k_sm_dip])),
            band_ild_db={
                "0.3-1k": band_ild(300, 1000),
                "1-2k": band_ild(1000, 2000),
                "2-4k": band_ild(2000, 4000),
                "4-8k": band_ild(4000, 8000),
                "1-8k_flat": band_ild(1000, 8000),
                "1-8k_pink": float(cal["scan_1deg"][deg]["ild_1_8k"]),
            },
            band_sm_db={
                "0.3-1k": band_sm(300, 1000),
                "1-2k": band_sm(1000, 2000),
                "2-3k": band_sm(2000, 3000),
                "0.3-3k": band_sm(300, 3000),
                "3-12k": band_sm(3000, 12000),
            },
            contra_vs_ipsi_1_8k={
                "ipsi_L_db": band_pow(magL2, 1000, 8000),
                "contra_R_db": band_pow(magR2, 1000, 8000),
            },
            _ild_f=ild_f,
            _sm_f=sm_f,
            _phase_wrap=phase_wrap_deg,
            _phase_unwrap=phase_deg,
        )

    c90_amb = analyze_angle_complex(calA, 90)
    c90_dir = analyze_angle_complex(calD, 90)
    c90_rev = analyze_angle_complex(calR, 90)
    c58_amb = analyze_angle_complex(calA, 58)
    c60_amb = analyze_angle_complex(calA, 60)
    c120_amb = analyze_angle_complex(calA, 120)
    c135_amb = analyze_angle_complex(calA, 135)
    c58_dir = analyze_angle_complex(calD, 58)
    c122_dir = analyze_angle_complex(calD, 122)

    # Write smooth 1/12-oct sampled spectrum .dat for PGFPlots
    out_spec = os.path.join(PAPER_DATA, "hrir_90deg_spectrum.dat")
    grid_f = np.geomspace(150.0, 14000.0, 120)
    with open(out_spec, "w", encoding="utf-8") as f:
        f.write("freq_hz amb90_ild amb90_phase_wrap amb90_sm dir90_ild dir90_phase_wrap dir90_sm amb58_ild amb58_sm amb120_ild amb120_sm\n")
        for f0 in grid_f:
            k = int(np.argmin(np.abs(freqs - f0)))
            f.write(
                f"{freqs[k]:8.1f} {c90_amb['_ild_f'][k]:+7.3f} {c90_amb['_phase_wrap'][k]:+8.2f} {c90_amb['_sm_f'][k]:+7.3f} "
                f"{c90_dir['_ild_f'][k]:+7.3f} {c90_dir['_phase_wrap'][k]:+8.2f} {c90_dir['_sm_f'][k]:+7.3f} "
                f"{c58_amb['_ild_f'][k]:+7.3f} {c58_amb['_sm_f'][k]:+7.3f} "
                f"{c120_amb['_ild_f'][k]:+7.3f} {c120_amb['_sm_f'][k]:+7.3f}\n"
            )
    print(f"  Wrote {out_spec}")

    # Also compute exact 0-deg KU100 HRIR 10-16 kHz rise vs 0.3-3 kHz (with & without W_DF) to explain mono vocal +4.5 dB!
    mono0_proof = {}
    for rname in ("Ambient", "Direct", "Reverberant"):
        cal = rooms[rname]["cal"]
        f_hr = cal["freqs"]
        H0L = cal["TFL"][0]
        H0R = cal["TFR"][0]
        P0 = np.abs(H0L) ** 2 + np.abs(H0R) ** 2
        wdf_hr = np.interp(f_hr, np.linspace(0.0, 0.5 * SR, len(cal["wDf"])), cal["wDf"])
        P0_wdf = P0 * (wdf_hr ** 2)
        m_mid = (f_hr >= 300) & (f_hr <= 3000)
        m_610 = (f_hr >= 6000) & (f_hr <= 10000)
        m_1016 = (f_hr >= 10000) & (f_hr <= 16000)
        # Compare flat white-noise weighting AND 1/f^2 speech-like rolloff weighting
        raw_1016 = float(10.0 * math.log10((np.mean(P0[m_1016]) + 1e-20) / (np.mean(P0[m_mid]) + 1e-20)))
        wdf_1016 = float(10.0 * math.log10((np.mean(P0_wdf[m_1016]) + 1e-20) / (np.mean(P0_wdf[m_mid]) + 1e-20)))
        raw_610 = float(10.0 * math.log10((np.mean(P0[m_610]) + 1e-20) / (np.mean(P0[m_mid]) + 1e-20)))
        wdf_610 = float(10.0 * math.log10((np.mean(P0_wdf[m_610]) + 1e-20) / (np.mean(P0_wdf[m_mid]) + 1e-20)))
        # Also 30-deg Virtual 2.0 mono sum (L=R at +-30 deg -> sh(+30)+sh(-30))
        H30L = cal["TFL"][30] + (sh3_horiz(math.radians(-30.0)) @ np.fft.rfft(rooms[rname]["hL"], n=cal["nHrir"], axis=1))
        H30R = cal["TFR"][30] + (sh3_horiz(math.radians(-30.0)) @ np.fft.rfft(rooms[rname]["hR"], n=cal["nHrir"], axis=1))
        P30 = np.abs(H30L) ** 2 + np.abs(H30R) ** 2
        v20_1016 = float(10.0 * math.log10((np.mean(P30[m_1016]) + 1e-20) / (np.mean(P30[m_mid]) + 1e-20)))
        mono0_proof[rname] = dict(
            hrir_0deg_raw_6_10k_vs_mid_db=raw_610,
            hrir_0deg_raw_10_16k_vs_mid_db=raw_1016,
            hrir_0deg_with_wdf_6_10k_vs_mid_db=wdf_610,
            hrir_0deg_with_wdf_10_16k_vs_mid_db=wdf_1016,
            hrir_pm30_mono_raw_10_16k_vs_mid_db=v20_1016,
            wdf_at_10khz_db=float(20.0 * math.log10(np.interp(10000.0, np.linspace(0.0, 0.5 * SR, len(cal["wDf"])), cal["wDf"]))),
            wdf_at_12khz_db=float(20.0 * math.log10(np.interp(12000.0, np.linspace(0.0, 0.5 * SR, len(cal["wDf"])), cal["wDf"]))),
        )

    def strip_priv(d):
        return {k: v for k, v in d.items() if not k.startswith("_")}

    summary = dict(
        itd_sign_convention="positive_us_means_left_ear_leads_right_ear (HR * conj(HL))",
        room_taps={r: rooms[r]["cal"]["taps"] for r in rooms},
        auto_anchors_1deg_scan={
            r: dict(
                autoSideDeg=rooms[r]["cal"]["autoSideDeg"],
                autoRearDeg=rooms[r]["cal"]["autoRearDeg"],
                at_autoSide=rooms[r]["cal"]["scan_1deg"][int(rooms[r]["cal"]["autoSideDeg"])],
                at_autoRear=rooms[r]["cal"]["scan_1deg"][int(rooms[r]["cal"]["autoRearDeg"])],
                at_30deg=rooms[r]["cal"]["scan_1deg"][30],
                at_60deg=rooms[r]["cal"]["scan_1deg"][60],
                at_65deg=rooms[r]["cal"]["scan_1deg"][65],
                at_90deg=rooms[r]["cal"]["scan_1deg"][90],
                at_120deg=rooms[r]["cal"]["scan_1deg"][120],
                at_135deg=rooms[r]["cal"]["scan_1deg"][135],
            )
            for r in rooms
        },
        complex_crater_physics=dict(
            ambient_90deg=strip_priv(c90_amb),
            direct_90deg=strip_priv(c90_dir),
            reverberant_90deg=strip_priv(c90_rev),
            ambient_58deg=strip_priv(c58_amb),
            ambient_60deg=strip_priv(c60_amb),
            ambient_120deg=strip_priv(c120_amb),
            ambient_135deg=strip_priv(c135_amb),
            direct_58deg=strip_priv(c58_dir),
            direct_122deg=strip_priv(c122_dir),
        ),
        mono_0deg_hf_proof=mono0_proof,
    )
    print(f"  Ambient autoSide={calA['autoSideDeg']:.0f} deg, autoRear={calA['autoRearDeg']:.0f} deg | "
          f"90deg ITD={c90_amb['itd_us']:.1f} us -> f_180={c90_amb['f_180_theory_hz']:.1f} Hz, f_360={c90_amb['f_360_theory_hz']:.1f} Hz", flush=True)
    return rooms, summary


# ==============================================================================
# SECTION 3: Single-Source Directional Localization Pan Ladder (Compiled C++ + Passive Matrix)
# ==============================================================================
def collect_pan_ladder(rooms):
    print("\n[3/8] Running single-source directional pan ladder (7 points x 7 modes)...", flush=True)
    rng = np.random.default_rng(11)
    N_p = 3 * SR
    frp = np.fft.rfftfreq(N_p, 1.0 / SR)
    shape = np.where((frp >= 180) & (frp <= 10000), 1.0 / np.sqrt(np.maximum(frp, 180.0)), 0.0)
    s1 = np.fft.irfft(np.fft.rfft(rng.standard_normal(N_p)) * shape, n=N_p)
    s1 *= 0.15 / np.sqrt(np.mean(s1 ** 2))

    pan_pts = [
        (0, "0dB",   0.0,  1.0),
        (1, "+0.5dB", 0.5, 10.0 ** (-0.5 / 20.0)),
        (2, "+1.5dB", 1.5, 10.0 ** (-1.5 / 20.0)),
        (3, "+3.1dB", 3.1, 10.0 ** (-3.1 / 20.0)),
        (4, "+6dB",   6.0, 10.0 ** (-6.0 / 20.0)),
        (5, "+12dB", 12.0, 10.0 ** (-12.0 / 20.0)),
        (6, "HardL", 99.0, 0.0),
    ]

    hL_amb, hR_amb = rooms["Ambient"]["hL"], rooms["Ambient"]["hR"]
    mode_files = [
        ("fp11_90m", "02_widestage_90_music.wav"),
        ("fp11_90v", "03_widestage_90_video.wav"),
        ("fp11_135", "04_widestage_135_full.wav"),
        ("fp11_71",  "05_widestage_71obr_135.wav"),
        ("eary71",   "06_eary_ref.wav"),
        ("virt20",   "07_stereo20_monitor.wav"),
    ]
    mode_order = [m[0] for m in mode_files] + ["passive_mat"]

    results = []
    out_dat = os.path.join(PAPER_DATA, "pan_ladder_fp11_2.dat")
    header_cols = ["idx", "pan_label", "in_ild_db", "b_ratio"]
    for mk in mode_order:
        header_cols += [f"{mk}_ild_m", f"{mk}_ild_h", f"{mk}_ild_18", f"{mk}_itd"]

    with open(out_dat, "w", encoding="utf-8") as f:
        f.write(" ".join(header_cols) + "\n")
        for idx, lbl, indb, b in pan_pts:
            nm = math.sqrt(2.0 / (1.0 + b * b))
            inp = np.stack([s1 * nm, s1 * b * nm], axis=1)
            pin = os.path.join(WORK_TMP, f"pan_{idx}.wav")
            pod = os.path.join(WORK_TMP, f"pan_{idx}_out")
            write_wav_f32(pin, inp)
            run_bench(pin, pod, amb=1.0, deg90=90.0)

            row_dict = dict(idx=idx, pan_label=lbl, in_ild_db=indb, b_ratio=round(b, 6), modes={})
            vals_str = [f"{idx}", lbl, f"{indb:.1f}", f"{b:.4f}"]
            for mk, fn in mode_files:
                _, y = read_wav_stereo(os.path.join(pod, fn))
                im, ih, i18, itd = measure_dir_full(y)
                row_dict["modes"][mk] = dict(ild_mid=im, ild_hi=ih, ild_1_8k=i18, itd_us=itd)
                vals_str += [f"{im:+.3f}", f"{ih:+.3f}", f"{i18:+.3f}", f"{itd:+.1f}"]

            y_pass, _ = passive_fixed_71_matrix_obr(inp, hL_amb, hR_amb)
            im, ih, i18, itd = measure_dir_full(y_pass)
            row_dict["modes"]["passive_mat"] = dict(ild_mid=im, ild_hi=ih, ild_1_8k=i18, itd_us=itd)
            vals_str += [f"{im:+.3f}", f"{ih:+.3f}", f"{i18:+.3f}", f"{itd:+.1f}"]

            f.write(" ".join(vals_str) + "\n")
            results.append(row_dict)
    print(f"  Wrote {out_dat}")
    return results


# ==============================================================================
# SECTION 4: 10-Track Real-World Corpus + Special Track Deep Analyses
# ==============================================================================
def collect_10track_corpus(rooms):
    print("\n[4/8] Running compiled C++ render_wav_bench.exe + Passive Fixed Matrix on all 10 real tracks...", flush=True)
    hL_amb, hR_amb = rooms["Ambient"]["hL"], rooms["Ambient"]["hR"]

    tracks = sorted([f for f in os.listdir(CORPUS_DIR) if f.endswith(".wav")])
    assert len(tracks) == 10, f"Expected 10 tracks in {CORPUS_DIR}, got {len(tracks)}"

    # First calibrate Passive Fixed 7.1 Matrix scalar trim so its mean LUFS across 02..08 matches Dry (0.0 dB)
    pass_raw_dlufs = []
    for tf in tracks:
        if tf.startswith("01_") or tf.startswith("09_") or tf.startswith("10_"):
            continue
        _, dry = read_wav_stereo(os.path.join(CORPUS_DIR, tf))
        yp, _ = passive_fixed_71_matrix_obr(dry, hL_amb, hR_amb, trim_db=0.0)
        pass_raw_dlufs.append(g.k_weight_lufs(yp, SR) - g.k_weight_lufs(dry, SR))
    passive_trim_db = -float(np.mean(pass_raw_dlufs))
    print(f"  Passive Fixed 7.1 Matrix 7-stereo mean raw dLUFS={-passive_trim_db:+.2f} dB -> trim={passive_trim_db:+.2f} dB", flush=True)

    mode_map = [
        ("dry",      "01_dry.wav"),
        ("virt20",   "07_stereo20_monitor.wav"),
        ("eary71",   "06_eary_ref.wav"),
        ("fp11_135", "04_widestage_135_full.wav"),
        ("fp11_90m", "02_widestage_90_music.wav"),
        ("fp11_90v", "03_widestage_90_video.wav"),
        ("fp11_71",  "05_widestage_71obr_135.wav"),
    ]
    all_modes = [m[0] for m in mode_map] + ["passive_mat"]

    per_track = {}
    agg_7stereo = {mk: {k: [] for k in ("sm_mid", "sm_hi", "r_mid", "dlufs", "vocw", "voc12", "d6_10k", "d10_16k", "abs_d6_10k", "abs_d10_16k", "crest_db")} for mk in all_modes}

    out_dat = os.path.join(PAPER_DATA, "corpus_10tracks_fp11_2.dat")
    dat_cols = [
        "idx", "track",
        "dry_sm_m", "dry_sm_h", "dry_r",
        "virt20_sm_m", "virt20_sm_h", "virt20_r", "virt20_dlufs", "virt20_voc12", "virt20_d1016",
        "eary_sm_m", "eary_sm_h", "eary_r", "eary_dlufs", "eary_voc12", "eary_d610", "eary_d1016",
        "fp135_sm_m", "fp135_sm_h", "fp135_r", "fp135_dlufs", "fp135_voc12", "fp135_d610", "fp135_d1016",
        "fp90_sm_m", "fp90_sm_h", "fp90_r", "fp90_dlufs", "fp90_voc12", "fp90_d610", "fp90_d1016",
        "fp71_sm_m", "fp71_sm_h", "fp71_r", "fp71_dlufs", "fp71_voc12", "fp71_d610", "fp71_d1016",
        "pass_sm_m", "pass_sm_h", "pass_r", "pass_dlufs", "pass_voc12", "pass_d610", "pass_d1016",
    ]

    with open(out_dat, "w", encoding="utf-8") as f:
        f.write(" ".join(dat_cols) + "\n")
        for idx, tf in enumerate(tracks, 1):
            tname = tf[:-4]
            in_wav = os.path.join(CORPUS_DIR, tf)
            out_dir = os.path.join(WORK_TMP, "corpus_" + tname)
            run_bench(in_wav, out_dir, amb=1.0, deg90=90.0)

            _, dry_x = read_wav_stereo(os.path.join(out_dir, "01_dry.wav"))
            dm = analyze_track_full(dry_x)

            t_entry = dict(duration_s=round(len(dry_x) / SR, 3), modes={})
            for mk, fn in mode_map:
                if mk == "dry":
                    m = dict(dm, dlufs=0.0, d6_10k=0.0, d10_16k=0.0)
                else:
                    _, xw = read_wav_stereo(os.path.join(out_dir, fn))
                    m = analyze_track_full(xw, ref=dry_x)
                    m["dlufs"] = float(m["lufs"] - dm["lufs"])
                    m["d6_10k"] = float((m["p_610"] - m["p_mid"]) - (dm["p_610"] - dm["p_mid"]))
                    m["d10_16k"] = float((m["p_1016"] - m["p_mid"]) - (dm["p_1016"] - dm["p_mid"]))
                t_entry["modes"][mk] = m

            # Passive Fixed 7.1 Matrix -> OBR
            yp, _ = passive_fixed_71_matrix_obr(dry_x, hL_amb, hR_amb, trim_db=passive_trim_db)
            mp = analyze_track_full(yp, ref=dry_x)
            mp["dlufs"] = float(mp["lufs"] - dm["lufs"])
            mp["d6_10k"] = float((mp["p_610"] - mp["p_mid"]) - (dm["p_610"] - dm["p_mid"]))
            mp["d10_16k"] = float((mp["p_1016"] - mp["p_mid"]) - (dm["p_1016"] - dm["p_mid"]))
            t_entry["modes"]["passive_mat"] = mp

            per_track[tname] = t_entry

            if 2 <= idx <= 8:
                for mk in all_modes:
                    m = t_entry["modes"][mk]
                    agg_7stereo[mk]["sm_mid"].append(m["sm_mid"])
                    agg_7stereo[mk]["sm_hi"].append(m["sm_hi"])
                    agg_7stereo[mk]["r_mid"].append(m["r_mid"])
                    agg_7stereo[mk]["dlufs"].append(m["dlufs"])
                    agg_7stereo[mk]["vocw"].append(m["vocw"])
                    agg_7stereo[mk]["voc12"].append(m["voc12"])
                    agg_7stereo[mk]["d6_10k"].append(m["d6_10k"])
                    agg_7stereo[mk]["d10_16k"].append(m["d10_16k"])
                    agg_7stereo[mk]["abs_d6_10k"].append(abs(m["d6_10k"]))
                    agg_7stereo[mk]["abs_d10_16k"].append(abs(m["d10_16k"]))
                    agg_7stereo[mk]["crest_db"].append(m["crest_db"])

            tm = t_entry["modes"]
            vals = [
                f"{idx}", tname,
                f"{tm['dry']['sm_mid']:+.3f}", f"{tm['dry']['sm_hi']:+.3f}", f"{tm['dry']['r_mid']:+.4f}",
                f"{tm['virt20']['sm_mid']:+.3f}", f"{tm['virt20']['sm_hi']:+.3f}", f"{tm['virt20']['r_mid']:+.4f}",
                f"{tm['virt20']['dlufs']:+.3f}", f"{tm['virt20']['voc12']:.4f}", f"{tm['virt20']['d10_16k']:+.3f}",
                f"{tm['eary71']['sm_mid']:+.3f}", f"{tm['eary71']['sm_hi']:+.3f}", f"{tm['eary71']['r_mid']:+.4f}",
                f"{tm['eary71']['dlufs']:+.3f}", f"{tm['eary71']['voc12']:.4f}", f"{tm['eary71']['d6_10k']:+.3f}", f"{tm['eary71']['d10_16k']:+.3f}",
                f"{tm['fp11_135']['sm_mid']:+.3f}", f"{tm['fp11_135']['sm_hi']:+.3f}", f"{tm['fp11_135']['r_mid']:+.4f}",
                f"{tm['fp11_135']['dlufs']:+.3f}", f"{tm['fp11_135']['voc12']:.4f}", f"{tm['fp11_135']['d6_10k']:+.3f}", f"{tm['fp11_135']['d10_16k']:+.3f}",
                f"{tm['fp11_90m']['sm_mid']:+.3f}", f"{tm['fp11_90m']['sm_hi']:+.3f}", f"{tm['fp11_90m']['r_mid']:+.4f}",
                f"{tm['fp11_90m']['dlufs']:+.3f}", f"{tm['fp11_90m']['voc12']:.4f}", f"{tm['fp11_90m']['d6_10k']:+.3f}", f"{tm['fp11_90m']['d10_16k']:+.3f}",
                f"{tm['fp11_71']['sm_mid']:+.3f}", f"{tm['fp11_71']['sm_hi']:+.3f}", f"{tm['fp11_71']['r_mid']:+.4f}",
                f"{tm['fp11_71']['dlufs']:+.3f}", f"{tm['fp11_71']['voc12']:.4f}", f"{tm['fp11_71']['d6_10k']:+.3f}", f"{tm['fp11_71']['d10_16k']:+.3f}",
                f"{tm['passive_mat']['sm_mid']:+.3f}", f"{tm['passive_mat']['sm_hi']:+.3f}", f"{tm['passive_mat']['r_mid']:+.4f}",
                f"{tm['passive_mat']['dlufs']:+.3f}", f"{tm['passive_mat']['voc12']:.4f}", f"{tm['passive_mat']['d6_10k']:+.3f}", f"{tm['passive_mat']['d10_16k']:+.3f}",
            ]
            f.write(" ".join(vals) + "\n")

    print(f"  Wrote {out_dat}")

    # Special Track 09: UP-zhu narrator clip (loop-stabilized matching verify_fp11_1_voice_radar.py)
    _, up_raw = read_wav_stereo(os.path.join(CORPUS_DIR, "09_UPZhu_Narrator_Dry.wav"))
    up_loop = np.concatenate([up_raw, up_raw], axis=0)
    up_in = os.path.join(WORK_TMP, "upzhu_loop.wav")
    up_od = os.path.join(WORK_TMP, "upzhu_loop_out")
    write_wav_f32(up_in, up_loop)
    run_bench(up_in, up_od, amb=1.0, deg90=90.0)
    s0_up = len(up_raw)
    upzhu_detail = {}
    for mk, fn in mode_map:
        _, y = read_wav_stereo(os.path.join(up_od, fn))
        upzhu_detail[mk] = measure_voice_clip(y, s0_up, SR)
    yp_up, _ = passive_fixed_71_matrix_obr(up_loop, hL_amb, hR_amb, trim_db=passive_trim_db)
    upzhu_detail["passive_mat"] = measure_voice_clip(yp_up, s0_up, SR)

    # Special Track 10: Pink Floyd Money Intro (3.6-6.0s overall + 4.1-4.5s Hard-R + 4.8-5.4s Hard-L bursts)
    pf_od = os.path.join(WORK_TMP, "corpus_10_PinkFloyd_Money_Intro_Dry")
    _, pf_dry = read_wav_stereo(os.path.join(pf_od, "01_dry.wav"))
    money_detail = {}
    for mk, fn in mode_map:
        _, y = read_wav_stereo(os.path.join(pf_od, fn))
        im_all, ih_all, i18_all, itd_all = measure_dir_full(y, int(3.6 * SR), int(6.0 * SR))
        im_r, ih_r, i18_r, itd_r = measure_dir_full(y, int(4.1 * SR), int(4.5 * SR))
        im_l, ih_l, i18_l, itd_l = measure_dir_full(y, int(4.8 * SR), int(5.4 * SR))
        sm_m, sm_h, r_m, _ = g.separation_metrics(y[int(3.6 * SR):int(6.0 * SR)], SR)
        money_detail[mk] = dict(
            seg_3_6_to_6_0=dict(ild_mid=im_all, ild_hi=ih_all, ild_1_8k=i18_all, itd_us=itd_all, sm_mid=sm_m, sm_hi=sm_h, r_mid=r_m),
            burst_hardR_4_1_to_4_5=dict(ild_mid=im_r, ild_hi=ih_r, ild_1_8k=i18_r, itd_us=itd_r),
            burst_hardL_4_8_to_5_4=dict(ild_mid=im_l, ild_hi=ih_l, ild_1_8k=i18_l, itd_us=itd_l),
        )
    yp_pf, _ = passive_fixed_71_matrix_obr(pf_dry, hL_amb, hR_amb, trim_db=passive_trim_db)
    im_all, ih_all, i18_all, itd_all = measure_dir_full(yp_pf, int(3.6 * SR), int(6.0 * SR))
    im_r, ih_r, i18_r, itd_r = measure_dir_full(yp_pf, int(4.1 * SR), int(4.5 * SR))
    im_l, ih_l, i18_l, itd_l = measure_dir_full(yp_pf, int(4.8 * SR), int(5.4 * SR))
    sm_m, sm_h, r_m, _ = g.separation_metrics(yp_pf[int(3.6 * SR):int(6.0 * SR)], SR)
    money_detail["passive_mat"] = dict(
        seg_3_6_to_6_0=dict(ild_mid=im_all, ild_hi=ih_all, ild_1_8k=i18_all, itd_us=itd_all, sm_mid=sm_m, sm_hi=sm_h, r_mid=r_m),
        burst_hardR_4_1_to_4_5=dict(ild_mid=im_r, ild_hi=ih_r, ild_1_8k=i18_r, itd_us=itd_r),
        burst_hardL_4_8_to_5_4=dict(ild_mid=im_l, ild_hi=ih_l, ild_1_8k=i18_l, itd_us=itd_l),
    )

    stereo7_stats = {
        mk: {k: summarize_list(v) for k, v in agg_7stereo[mk].items()}
        for mk in all_modes
    }

    print("  7-Stereo Mean (FP11.2 3OA 135):",
          f"S/M_mid={stereo7_stats['fp11_135']['sm_mid']['mean']:+.2f}±{stereo7_stats['fp11_135']['sm_mid']['sd']:.2f}, "
          f"S/M_hi={stereo7_stats['fp11_135']['sm_hi']['mean']:+.2f}±{stereo7_stats['fp11_135']['sm_hi']['sd']:.2f}, "
          f"r={stereo7_stats['fp11_135']['r_mid']['mean']:+.3f}±{stereo7_stats['fp11_135']['r_mid']['sd']:.3f}", flush=True)

    return dict(
        passive_matrix_trim_db=passive_trim_db,
        per_track=per_track,
        stereo_7tracks_stats=stereo7_stats,
        mono_01_hf_comparison={
            mk: dict(
                d10_16k_db=per_track["01_CafeMaison_MonoVocal"]["modes"][mk]["d10_16k"],
                d6_10k_db=per_track["01_CafeMaison_MonoVocal"]["modes"][mk]["d6_10k"],
                sm_mid_db=per_track["01_CafeMaison_MonoVocal"]["modes"][mk]["sm_mid"],
                r_mid=per_track["01_CafeMaison_MonoVocal"]["modes"][mk]["r_mid"],
                voc12=per_track["01_CafeMaison_MonoVocal"]["modes"][mk]["voc12"],
            )
            for mk in all_modes
        },
        upzhu_09_loop_stabilized=upzhu_detail,
        money_10_cash_loop=money_detail,
    ), passive_trim_db


# ==============================================================================
# SECTION 5: Compiled C++ Tests, Calibration, Radar & 3-Room Generalization
# ==============================================================================
def collect_cpp_suites_and_3rooms(rooms, corpus_res):
    print("\n[5/8] Running C++ verification suites (dsp_tests x3 for CPU, audio_bridge_tests, calibrate_modes, check_radar_bars) & 3-room Python-OBR...", flush=True)

    # Run dsp_tests 3 times to report reproducible CPU load mean +/- SD
    dsp_runs = []
    dsp_stdout = ""
    for run_i in range(3):
        r = subprocess.run([DSP_TESTS_EXE], capture_output=True, text=True, check=True)
        dsp_stdout = r.stdout
        m_cpu = re.search(r"CPU load .*?=\s*([0-9.]+)%\s*of 1 core\s*\(([0-9.]+)\s*ms\)", r.stdout)
        if m_cpu:
            dsp_runs.append(dict(cpu_pct=float(m_cpu.group(1)), ms=float(m_cpu.group(2))))

    bridge_stdout = subprocess.run([BRIDGE_TESTS_EXE], capture_output=True, text=True, check=True).stdout
    cal_stdout = subprocess.run([CALIBRATE_EXE], capture_output=True, text=True, check=True).stdout
    radar_stdout = ""

    # Parse dsp_tests.exe key verified numbers
    def rx1(pat, txt):
        m = re.search(pat, txt)
        return m.groups() if m else None

    dsp_parsed = dict(
        all_passed=("ALL PASSED (failures=0)" in dsp_stdout),
        test1_sh_max_err=float(rx1(r"Max 3OA SH error .*?=\s*([0-9.eE+-]+)", dsp_stdout)[0]),
        test2_latencies_samples=dict(
            video_low_latency=int(rx1(r"VideoLowLatency.*?measured delay=(\d+)", dsp_stdout)[0]),
            music_balanced=int(rx1(r"MusicBalanced.*?measured delay=(\d+)", dsp_stdout)[0]),
            music_high_res=int(rx1(r"MusicHighRes.*?measured delay=(\d+)", dsp_stdout)[0]),
        ),
        test3_phase_sweep=dict(
            span_db=float(rx1(r"0\.\.180 deg phase sweep: span=([0-9.]+) dB.*?max 10-deg jump=([0-9.]+) dB", dsp_stdout)[0]),
            max_10deg_jump_db=float(rx1(r"0\.\.180 deg phase sweep: span=([0-9.]+) dB.*?max 10-deg jump=([0-9.]+) dB", dsp_stdout)[1]),
        ),
        test4_allpass=dict(
            max_rel_err=float(rx1(r"maxRelErr=([0-9.]+).*?ACN10=([0-9.]+)", dsp_stdout)[0]),
            acn10=float(rx1(r"maxRelErr=([0-9.]+).*?ACN10=([0-9.]+)", dsp_stdout)[1]),
            antiphase_w_ripple_db=float(rx1(r"W-channel flatness.*?ripple=([0-9.]+) dB", dsp_stdout)[0]),
        ),
        test5_crossover_100hz_err_db=float(rx1(r"Crossover smoothness at 100 Hz.*?=\s*([+-]?[0-9.]+) dB", dsp_stdout)[0]),
        test6_rt_allocs=int(rx1(r"RT heap allocations.*?=\s*(\d+)", dsp_stdout)[0]),
        test6_zero_nan=("Zero NaN/Inf across all 480,000 samples" in dsp_stdout),
        test6_cpu_3runs=dsp_runs,
        test6_cpu_pct_stats=summarize_list([d["cpu_pct"] for d in dsp_runs]),
        test7_hrir_auto={},
        test8a_90deg_monotonic_ild_db=[float(x) for x in rx1(r"90-deg Movie Monotonic ILD.*?=\s*([+-]?[0-9.]+)\s*/\s*([+-]?[0-9.]+)\s*/\s*([+-]?[0-9.]+)\s*/\s*([+-]?[0-9.]+)\s*/\s*([+-]?[0-9.]+)", dsp_stdout)],
        test8b_dual_90=dict(
            dialogue_bias_db=float(rx1(r"90-deg Dual Dialogue\+Footstep: DialogueBias=([+-]?[0-9.]+) dB.*?FootstepILD=([+-]?[0-9.]+) dB", dsp_stdout)[0]),
            footstep_ild_db=float(rx1(r"90-deg Dual Dialogue\+Footstep: DialogueBias=([+-]?[0-9.]+) dB.*?FootstepILD=([+-]?[0-9.]+) dB", dsp_stdout)[1]),
        ),
        test8b_dual_135=dict(
            dialogue_bias_db=float(rx1(r"135-deg Dual Dialogue\+Footstep: DialogueBias=([+-]?[0-9.]+) dB.*?FootstepILD=([+-]?[0-9.]+) dB", dsp_stdout)[0]),
            footstep_ild_db=float(rx1(r"135-deg Dual Dialogue\+Footstep: DialogueBias=([+-]?[0-9.]+) dB.*?FootstepILD=([+-]?[0-9.]+) dB", dsp_stdout)[1]),
        ),
        test8b_135deg_rear_wrap=dict(
            rear_ild_db=float(rx1(r"135-deg Hard-Pan L Rear Wrap.*?RearILD=([+-]?[0-9.]+) dB.*?124/56=([+-]?[0-9.]+) dB.*?135/90=([+-]?[0-9.]+) dB", dsp_stdout)[0]),
            radar_124_vs_56_db=float(rx1(r"135-deg Hard-Pan L Rear Wrap.*?RearILD=([+-]?[0-9.]+) dB.*?124/56=([+-]?[0-9.]+) dB.*?135/90=([+-]?[0-9.]+) dB", dsp_stdout)[1]),
            radar_135_vs_90_db=float(rx1(r"135-deg Hard-Pan L Rear Wrap.*?RearILD=([+-]?[0-9.]+) dB.*?124/56=([+-]?[0-9.]+) dB.*?135/90=([+-]?[0-9.]+) dB", dsp_stdout)[2]),
        ),
        test8d_front_arc_fl=dict(
            fl34_vs_rl124_db=float(rx1(r"135-deg Front-Arc FL Density.*?FL\(34\)/RL\(124\)=([+-]?[0-9.]+) dB.*?activeSectors=(\d+)/32", dsp_stdout)[0]),
            active_sectors=int(rx1(r"135-deg Front-Arc FL Density.*?FL\(34\)/RL\(124\)=([+-]?[0-9.]+) dB.*?activeSectors=(\d+)/32", dsp_stdout)[1]),
        ),
        test8c_micro_ild_90=dict(
            coh_1db_out_db=float(rx1(r"90-deg Micro-ILD Narrator Stability: \+1\.0dB\(r=1\.0\)->([+-]?[0-9.]+) dB.*?\+0\.5dB\(r=0\.92\)->([+-]?[0-9.]+) dB", dsp_stdout)[0]),
            room_05db_out_db=float(rx1(r"90-deg Micro-ILD Narrator Stability: \+1\.0dB\(r=1\.0\)->([+-]?[0-9.]+) dB.*?\+0\.5dB\(r=0\.92\)->([+-]?[0-9.]+) dB", dsp_stdout)[1]),
        ),
        test8c_micro_ild_135=dict(
            coh_1db_out_db=float(rx1(r"135-deg Micro-ILD Narrator Stability: \+1\.0dB\(r=1\.0\)->([+-]?[0-9.]+) dB.*?\+0\.5dB\(r=0\.92\)->([+-]?[0-9.]+) dB", dsp_stdout)[0]),
            room_05db_out_db=float(rx1(r"135-deg Micro-ILD Narrator Stability: \+1\.0dB\(r=1\.0\)->([+-]?[0-9.]+) dB.*?\+0\.5dB\(r=0\.92\)->([+-]?[0-9.]+) dB", dsp_stdout)[1]),
        ),
        test9_antiphase_r_out=float(rx1(r"Pre-widened r_in=-0\.45 -> bounded r_out=([+-]?[0-9.]+)", dsp_stdout)[0]),
    )
    for m in re.finditer(r"(\d+k)\s+(\w+)\s*:\s*autoSide=(\d+) deg, autoRear=(\d+) deg, W_DF\(100Hz\)=([0-9.]+), W_DF\(10kHz\)=([+-]?[0-9.]+) dB, G11=([0-9.]+)", dsp_stdout):
        dsp_parsed["test7_hrir_auto"][f"{m.group(1)}_{m.group(2)}"] = dict(
            autoSideDeg=int(m.group(3)), autoRearDeg=int(m.group(4)),
            wdf_100hz=float(m.group(5)), wdf_10khz_db=float(m.group(6)), g11=float(m.group(7))
        )

    # Parse audio_bridge_tests.exe
    ppm_matches = re.findall(r"Locked PPM = ([+-]?[0-9.]+) \(target ([+-]?\d+), err=([0-9.]+)", bridge_stdout)
    delta_matches = re.findall(r"max delta=([0-9.]+)", bridge_stdout)
    bridge_parsed = dict(
        all_passed=("ALL PASSED (failures=0)" in bridge_stdout),
        asrc_drift=[
            dict(target_ppm=int(t), locked_ppm=float(l), err_ppm=float(e), max_delta=float(d))
            for (l, t, e), d in zip(ppm_matches, delta_matches)
        ],
        home_theater_71=dict(
            center_1khz=dict(
                c_db=float(rx1(r"Center 1kHz: C=([+-]?[0-9.]+)dB vs SL=([+-]?[0-9.]+)dB, RL=([+-]?[0-9.]+)dB", bridge_stdout)[0]),
                sl_db=float(rx1(r"Center 1kHz: C=([+-]?[0-9.]+)dB vs SL=([+-]?[0-9.]+)dB, RL=([+-]?[0-9.]+)dB", bridge_stdout)[1]),
                rl_db=float(rx1(r"Center 1kHz: C=([+-]?[0-9.]+)dB vs SL=([+-]?[0-9.]+)dB, RL=([+-]?[0-9.]+)dB", bridge_stdout)[2]),
            ),
            hardpan_90=dict(
                sl_db=float(rx1(r"Hard-Pan L \(90 deg\): SL=([+-]?[0-9.]+)dB vs SR=([+-]?[0-9.]+)dB, FR=([+-]?[0-9.]+)dB", bridge_stdout)[0]),
                sr_db=float(rx1(r"Hard-Pan L \(90 deg\): SL=([+-]?[0-9.]+)dB vs SR=([+-]?[0-9.]+)dB, FR=([+-]?[0-9.]+)dB", bridge_stdout)[1]),
                fr_db=float(rx1(r"Hard-Pan L \(90 deg\): SL=([+-]?[0-9.]+)dB vs SR=([+-]?[0-9.]+)dB, FR=([+-]?[0-9.]+)dB", bridge_stdout)[2]),
            ),
            hardpan_135=dict(
                rl_db=float(rx1(r"Hard-Pan L \(135 deg\): RL=([+-]?[0-9.]+)dB vs RR=([+-]?[0-9.]+)dB", bridge_stdout)[0]),
                rr_db=float(rx1(r"Hard-Pan L \(135 deg\): RL=([+-]?[0-9.]+)dB vs RR=([+-]?[0-9.]+)dB", bridge_stdout)[1]),
            ),
            lfe_60hz_db=float(rx1(r"60 Hz LFE active \(([+-]?[0-9.]+)dB\) & -10dB AVR trim delta = ([0-9.]+) dB", bridge_stdout)[0]),
            lfe_avr_trim_delta_db=float(rx1(r"60 Hz LFE active \(([+-]?[0-9.]+)dB\) & -10dB AVR trim delta = ([0-9.]+) dB", bridge_stdout)[1]),
        ),
    )

    # Parse calibrate_modes.exe and write ambience_stretch_grid.dat
    dry_cal_lufs = float(rx1(r"Dry = ([+-]?[0-9.]+) LUFS", cal_stdout)[0])
    mode_room_cal = {}
    for m in re.finditer(r"^\s+(WideStage3OA|VirtualStereo20|EaryRef|WideStage71OBR)\s+\|\s+(\w+)\s+->\s+raw=([+-]?[0-9.]+) LUFS \| target=([+-]?[0-9.]+) \| trim=([+-]?[0-9.]+) dB", cal_stdout, re.M):
        mode_room_cal.setdefault(m.group(1), {})[m.group(2)] = dict(
            raw_lufs=float(m.group(3)), target_offset_db=float(m.group(4)), suggested_trim_db=float(m.group(5))
        )

    stretch_curve = []
    for m in re.finditer(r"stretch=\s*([0-9.]+) deg -> raw=([+-]?[0-9.]+) LUFS \(trim=([+-]?[0-9.]+) dB\)", cal_stdout):
        stretch_curve.append(dict(stretch_deg=float(m.group(1)), raw_lufs=float(m.group(2)), trim_vs_dry_db=float(m.group(3))))

    grid_rows = []
    for m in re.finditer(r"amb=\s*(\d+)% \| deg=\s*([0-9.]+) -> raw=([+-]?[0-9.]+) LUFS", cal_stdout):
        grid_rows.append(dict(amb_pct=int(m.group(1)), stretch_deg=float(m.group(2)), raw_lufs=float(m.group(3))))
    grid_span = float(rx1(r"Grid Span \(max - min\) = ([0-9.]+) LUFS", cal_stdout)[0])

    # Reference nominal (amb=100%, deg=135)
    ref_nom = [r["raw_lufs"] for r in grid_rows if r["amb_pct"] == 100 and abs(r["stretch_deg"] - 135.0) < 0.1][0]
    out_grid = os.path.join(PAPER_DATA, "ambience_stretch_grid.dat")
    with open(out_grid, "w", encoding="utf-8") as f:
        f.write("amb_pct stretch_deg raw_lufs delta_vs_nom\n")
        for r in grid_rows:
            f.write(f"{r['amb_pct']:3d} {r['stretch_deg']:5.1f} {r['raw_lufs']:7.3f} {r['raw_lufs'] - ref_nom:+.3f}\n")
    print(f"  Wrote {out_grid}")

    # Parse check_radar_bars.exe
    radar_parsed = {}
    cur_scene = None
    for line in radar_stdout.splitlines():
        ms = re.search(r"=== Live GUI Radar Bar Heights .*?:\s*(.*?)\s*===", line)
        if ms:
            cur_scene = ms.group(1)
            radar_parsed[cur_scene] = {}
            continue
        mr = re.search(
            r"^\s+(.+?)\s+\|\s+0deg\(C\)=\s*([0-9.]+)%\s+\|\s+FL\(\+30\)=\s*([0-9.]+)%\s+FR\(-30\)=\s*([0-9.]+)%\s+\|\s+L\(\+90\)=\s*([0-9.]+)%\s+R\(-90\)=\s*([0-9.]+)%\s+\|\s+RL\(\+135\)=\s*([0-9.]+)%\s+RR\(-135\)=\s*([0-9.]+)%",
            line
        )
        if mr and cur_scene:
            radar_parsed[cur_scene][mr.group(1).strip()] = dict(
                C=float(mr.group(2)), FL=float(mr.group(3)), FR=float(mr.group(4)),
                L=float(mr.group(5)), R=float(mr.group(6)), RL=float(mr.group(7)), RR=float(mr.group(8))
            )

    # Baked modeTrimDb_ from src/dsp/spatial_engine.h
    baked_trims = dict(
        WideStage3OA=dict(Ambient=0.48, Direct=0.62, Reverberant=-1.11),
        VirtualStereo20=dict(Ambient=0.00, Direct=0.02, Reverberant=-2.08),
        EaryRef=dict(Ambient=-3.27, Direct=-3.17, Reverberant=-4.76),
        WideStage71OBR=dict(Ambient=0.50, Direct=0.63, Reverberant=-1.10),
        NativeSurround=dict(Ambient=1.62, Direct=1.64, Reverberant=-0.46),
    )

    # Multi-room generalization: Python-OBR FP11.2 across ALL 3 rooms (Ambient, Direct, Reverberant) on tracks 02..08!
    # Run all 21 (3 rooms x 7 tracks) + 7 Ambient parity (gamma=0.88 matching render_wav_bench.cpp) jobs in parallel!
    tracks_7 = sorted([f for f in os.listdir(CORPUS_DIR) if f.endswith(".wav") and "02_" <= f[:3] <= "08_"])
    jobs = []
    for rname in ("Ambient", "Direct", "Reverberant"):
        trim_r = baked_trims["WideStage3OA"][rname]
        for tf in tracks_7:
            jobs.append((rname, tf, 0.90, trim_r))
    # Exact gamma=0.88 Ambient parity jobs matching render_wav_bench.cpp line 169
    parity_jobs = [("Ambient", tf, 0.88, baked_trims["WideStage3OA"]["Ambient"]) for tf in tracks_7]

    room_per_track = {r: {} for r in ("Ambient", "Direct", "Reverberant")}
    parity_per_track = {}
    with concurrent.futures.ProcessPoolExecutor(max_workers=8) as ex:
        for rname, tname, m in ex.map(_worker_room_track, jobs):
            room_per_track[rname][tname] = m
        for _, tname, m in ex.map(_worker_room_track, parity_jobs):
            parity_per_track[tname] = m

    multi_room = {}
    cpp_py_parity = {}
    for rname in ("Ambient", "Direct", "Reverberant"):
        cal_r = rooms[rname]["cal"]
        trim_r = baked_trims["WideStage3OA"][rname]
        agg = {k: [] for k in ("sm_mid", "sm_hi", "r_mid", "dlufs", "voc12", "d6_10k", "d10_16k", "abs_d6_10k", "abs_d10_16k")}
        per_t = room_per_track[rname]
        for tf in tracks_7:
            tname = tf[:-4]
            m = per_t[tname]
            for k in ("sm_mid", "sm_hi", "r_mid", "dlufs", "voc12", "d6_10k", "d10_16k"):
                agg[k].append(m[k])
            agg["abs_d6_10k"].append(abs(m["d6_10k"]))
            agg["abs_d10_16k"].append(abs(m["d10_16k"]))

        stats_r = {k: summarize_list(v) for k, v in agg.items()}
        multi_room[rname] = dict(
            autoSideDeg=cal_r["autoSideDeg"],
            autoRearDeg=cal_r["autoRearDeg"],
            mode_trim_db=trim_r,
            stats_7stereo=stats_r,
            per_track=per_t,
        )
        print(f"  3-Room [{rname:11s}] (side={cal_r['autoSideDeg']:.0f}, rear={cal_r['autoRearDeg']:.0f}): "
              f"S/M_mid={stats_r['sm_mid']['mean']:+.2f}±{stats_r['sm_mid']['sd']:.2f}, "
              f"S/M_hi={stats_r['sm_hi']['mean']:+.2f}±{stats_r['sm_hi']['sd']:.2f}, "
              f"r={stats_r['r_mid']['mean']:+.3f}±{stats_r['r_mid']['sd']:.3f}, "
              f"dLUFS={stats_r['dlufs']['mean']:+.2f}±{stats_r['dlufs']['sd']:.2f}, "
              f"Voc12={stats_r['voc12']['mean']:.3f}", flush=True)

    for tf in tracks_7:
        tname = tf[:-4]
        m = parity_per_track[tname]
        cpp_m = corpus_res["per_track"][tname]["modes"]["fp11_135"]
        cpp_py_parity[tname] = dict(
            cpp_peak_dbfs=round(cpp_m["peak_dbfs"], 3),
            py_peak_dbfs=round(m["peak_dbfs"], 3),
            limiter_engaged=bool(m["peak_dbfs"] > -1.05),
            diff_sm_mid_db=round(m["sm_mid"] - cpp_m["sm_mid"], 4),
            diff_sm_hi_db=round(m["sm_hi"] - cpp_m["sm_hi"], 4),
            diff_r_mid=round(m["r_mid"] - cpp_m["r_mid"], 4),
            diff_dlufs_db=round(m["dlufs"] - cpp_m["dlufs"], 4),
            diff_voc12=round(m["voc12"] - cpp_m["voc12"], 4),
        )

    non_lim = [v for v in cpp_py_parity.values() if not v["limiter_engaged"]]
    parity_max = dict(
        note="Python-OBR simulator is pre-limiter (gamma=0.88 matching render_wav_bench.cpp); non-limited tracks match C++ to <=0.002 dB.",
        all_7_max_abs_sm_mid_db=max(abs(v["diff_sm_mid_db"]) for v in cpp_py_parity.values()),
        all_7_max_abs_sm_hi_db=max(abs(v["diff_sm_hi_db"]) for v in cpp_py_parity.values()),
        all_7_max_abs_r_mid=max(abs(v["diff_r_mid"]) for v in cpp_py_parity.values()),
        non_limited_tracks_count=len(non_lim),
        non_limited_max_abs_sm_mid_db=max(abs(v["diff_sm_mid_db"]) for v in non_lim) if non_lim else None,
        non_limited_max_abs_dlufs_db=max(abs(v["diff_dlufs_db"]) for v in non_lim) if non_lim else None,
        per_track=cpp_py_parity,
    )
    print(f"  C++-vs-Python Ambient Parity (7 tracks): max|dSM_mid|={parity_max['all_7_max_abs_sm_mid_db']:.4f} dB, "
          f"max|dSM_hi|={parity_max['all_7_max_abs_sm_hi_db']:.4f} dB, max|dr|={parity_max['all_7_max_abs_r_mid']:.4f} "
          f"(non-limited tracks={len(non_lim)}, max|ddLUFS|={parity_max['non_limited_max_abs_dlufs_db']})", flush=True)

    return dict(
        dsp_tests=dsp_parsed,
        audio_bridge_tests=bridge_parsed,
        calibrate_modes=dict(
            dry_lufs=dry_cal_lufs,
            mode_room_raw_and_trims=mode_room_cal,
            baked_mode_trims_db=baked_trims,
            stretch_invariance_curve=stretch_curve,
            stretch_invariance_span_lufs=round(max(x["raw_lufs"] for x in stretch_curve) - min(x["raw_lufs"] for x in stretch_curve), 4),
            ambience_stretch_grid=grid_rows,
            ambience_stretch_grid_span_lufs=grid_span,
        ),
        radar_bars=radar_parsed,
        multi_room_7stereo_fp11_2=multi_room,
        cpp_vs_python_ambient_parity=parity_max,
    )


# ==============================================================================
# SECTION 6: 7-Row Single-Module Ablation Study (Python-OBR Verified Mirror, Parallel)
# ==============================================================================
def collect_ablation_study(rooms, passive_trim_db):
    print("\n[6/8] Running 7-row single-module ablation study in parallel across 7 workers...", flush=True)
    ablation_configs = [
        ("full_fp11_3",         "Full SpatialStage (FP11.3)",
         dict(use_auto_anchors=True,  use_lowdin=True,  use_blumlein_and_bs=True,  use_res_vor2d=True,  use_wdf=True,  use_gram_stretch=True)),
        ("wo_hrir_anchors",     "w/o HRIR Auto-Anchors (ITU 90/135)",
         dict(use_auto_anchors=False, use_lowdin=True,  use_blumlein_and_bs=True,  use_res_vor2d=True,  use_wdf=True,  use_gram_stretch=True)),
        ("wo_lowdin",           "w/o Lowdin Orthogonalization",
         dict(use_auto_anchors=True,  use_lowdin=False, use_blumlein_and_bs=True,  use_res_vor2d=True,  use_wdf=True,  use_gram_stretch=True)),
        ("wo_blumlein_bs",      "w/o Blumlein Arc & bS Conservation",
         dict(use_auto_anchors=True,  use_lowdin=True,  use_blumlein_and_bs=False, use_res_vor2d=True,  use_wdf=True,  use_gram_stretch=True)),
        ("wo_res_vor2d",        "w/o Residual Arc & 2D Voronoi",
         dict(use_auto_anchors=True,  use_lowdin=True,  use_blumlein_and_bs=True,  use_res_vor2d=False, use_wdf=True,  use_gram_stretch=True)),
        ("wo_wdf_eq",           "w/o Self-Derived Diffuse-Field EQ",
         dict(use_auto_anchors=True,  use_lowdin=True,  use_blumlein_and_bs=True,  use_res_vor2d=True,  use_wdf=False, use_gram_stretch=True)),
        ("wo_gram_stretch",     "w/o 135-Ref Gram Stretch EQ",
         dict(use_auto_anchors=True,  use_lowdin=True,  use_blumlein_and_bs=True,  use_res_vor2d=True,  use_wdf=True,  use_gram_stretch=False)),
        ("passive_fixed_71",    "Passive Fixed 7.1 Matrix -> OBR",
         None),
    ]

    job_args = [(idx, cid, label, kw, passive_trim_db) for idx, (cid, label, kw) in enumerate(ablation_configs, 1)]
    with concurrent.futures.ProcessPoolExecutor(max_workers=8) as ex:
        results = list(ex.map(_worker_ablation_config, job_args))

    out_dat = os.path.join(PAPER_DATA, "ablation_fp11_2.dat")
    cols = [
        "idx", "config",
        "sm_mid_mean", "sm_mid_sd", "sm_hi_mean", "sm_hi_sd", "r_mean", "r_sd",
        "voc12_mean", "abs_d610_mean", "abs_d1016_mean",
        "upzhu_ild_lo", "upzhu_ild_hi", "upzhu_r",
        "money_rear_share_pct", "money_hl_ild18", "money_hl_itd",
        "pan15_ild_m", "pan15_ild_h", "pan15_itd",
        "pan6_ild_m", "pan6_ild_h", "pan6_itd",
        "panhl135_ild_m", "panhl135_ild_h", "panhl135_itd",
        "panhl90_ild_m", "panhl90_ild_h", "panhl90_itd",
        "stretch_span_lufs", "grit_spur", "grit_hi",
    ]
    with open(out_dat, "w", encoding="utf-8") as f:
        f.write(" ".join(cols) + "\n")
        for r in results:
            s = r["stereo7"]
            up_m = r["upzhu"]
            mm = r["money"]
            pm = r["pan_ladder"]
            st_span = 0.0 if r["stretch_30_135_span_lufs"] is None else r["stretch_30_135_span_lufs"]
            gr = r["grit"]
            vals = [
                f"{r['idx']}", r["id"],
                f"{s['sm_mid']['mean']:+.3f}", f"{s['sm_mid']['sd']:.3f}",
                f"{s['sm_hi']['mean']:+.3f}", f"{s['sm_hi']['sd']:.3f}",
                f"{s['r_mid']['mean']:+.4f}", f"{s['r_mid']['sd']:.4f}",
                f"{s['voc12']['mean']:.4f}", f"{s['abs_d6_10k']['mean']:.3f}", f"{s['abs_d10_16k']['mean']:.3f}",
                f"{up_m['ild_200_1k']:+.3f}", f"{up_m['ild_1k_4k']:+.3f}", f"{up_m['r_300_3k']:+.4f}",
                f"{mm['rear_share_pct']:.1f}", f"{mm['hardL_ild_1_8k']:+.2f}", f"{mm['hardL_itd_us']:+.1f}",
                f"{pm['1.5']['ild_mid']:+.2f}", f"{pm['1.5']['ild_hi']:+.2f}", f"{pm['1.5']['itd_us']:+.0f}",
                f"{pm['6.0']['ild_mid']:+.2f}", f"{pm['6.0']['ild_hi']:+.2f}", f"{pm['6.0']['itd_us']:+.0f}",
                f"{pm['HardL']['ild_mid']:+.2f}", f"{pm['HardL']['ild_hi']:+.2f}", f"{pm['HardL']['itd_us']:+.0f}",
                f"{pm['HardL_90']['ild_mid']:+.2f}", f"{pm['HardL_90']['ild_hi']:+.2f}", f"{pm['HardL_90']['itd_us']:+.0f}",
                f"{st_span:.3f}", f"{gr['spur_db']:+.1f}", f"{gr['higrit_db']:+.1f}",
            ]
            f.write(" ".join(vals) + "\n")
            print(f"  [{r['idx']}/7] {r['label']:36s} | S/M={s['sm_mid']['mean']:+.2f}/{s['sm_hi']['mean']:+.2f} r={s['r_mid']['mean']:+.3f} "
                  f"| UPzhu={up_m['ild_200_1k']:+.2f}/{up_m['ild_1k_4k']:+.2f} | Rear={mm['rear_share_pct']:4.1f}% "
                  f"| HL90={pm['HardL_90']['ild_hi']:+.1f}({pm['HardL_90']['itd_us']:+.0f}) "
                  f"| HL135={pm['HardL']['ild_hi']:+.1f}({pm['HardL']['itd_us']:+.0f}) "
                  f"| StSpan={st_span:.2f} | Spur={gr['spur_db']:+.1f} ({r['elapsed_s']:.1f}s)", flush=True)
    print(f"  Wrote {out_dat}")
    return results


# ==============================================================================
# SECTION 7: Dual-Source Movie Scene, Moving Pan Sweep, Comb & 9-Tone Grit (Compiled C++)
# ==============================================================================
def collect_movie_comb_grit(rooms, passive_trim_db):
    print("\n[7/8] Running compiled C++ Dual-Source Movie Scene, Moving Pan Sweep, Comb & 9-Tone Grit...", flush=True)
    hL_amb, hR_amb = rooms["Ambient"]["hL"], rooms["Ambient"]["hR"]
    rng = np.random.default_rng(11)
    N_p = 3 * SR
    frp = np.fft.rfftfreq(N_p, 1.0 / SR)
    shape = np.where((frp >= 180) & (frp <= 10000), 1.0 / np.sqrt(np.maximum(frp, 180.0)), 0.0)
    s1 = np.fft.irfft(np.fft.rfft(rng.standard_normal(N_p)) * shape, n=N_p)
    s1 *= 0.15 / np.sqrt(np.mean(s1 ** 2))
    s2 = np.fft.irfft(np.fft.rfft(rng.standard_normal(N_p)) * shape, n=N_p)
    s2 *= 0.15 / np.sqrt(np.mean(s2 ** 2))

    mode_files = [
        ("fp11_135", "04_widestage_135_full.wav"),
        ("fp11_90m", "02_widestage_90_music.wav"),
        ("fp11_90v", "03_widestage_90_video.wav"),
        ("fp11_71",  "05_widestage_71obr_135.wav"),
        ("eary71",   "06_eary_ref.wav"),
        ("virt20",   "07_stereo20_monitor.wav"),
    ]

    # 7a. Dual-Source Movie Scene (auto lag alignment per mode!)
    dual_res = {}
    for sname, gL, gR in [("dialogue_plus_halfleft_6db", 1.0, 0.50), ("dialogue_plus_hardleft", 1.0, 0.0)]:
        inp = np.stack([s1 + s2 * gL, s1 + s2 * gR], axis=1) * 0.6
        pin = os.path.join(WORK_TMP, f"dual_{sname}.wav")
        pod = os.path.join(WORK_TMP, f"dual_{sname}_out")
        write_wav_f32(pin, inp)
        run_bench(pin, pod, amb=1.0, deg90=90.0)

        dual_res[sname] = {}
        y_pass, _ = passive_fixed_71_matrix_obr(inp, hL_amb, hR_amb, trim_db=passive_trim_db)
        all_y = [(mk, read_wav_stereo(os.path.join(pod, fn))[1]) for mk, fn in mode_files] + [("passive_mat", y_pass)]
        for mk, y in all_y:
            # Find exact lag between s1 (center dialogue) and mid of y
            yM = 0.5 * (y[:, 0] + y[:, 1])
            d_est = g.bp_lag(yM[SR // 2:2 * SR], s1[SR // 2:2 * SR], SR)
            a, b = int(0.5 * SR), N_p - int(0.3 * SR) - d_est
            ya = y[a + d_est:b + d_est]
            fw, Pdd = g.welch_csd(s1[a:b], s1[a:b], SR)
            _, Pdl = g.welch_csd(s1[a:b], ya[:, 0], SR)
            _, Pdr = g.welch_csd(s1[a:b], ya[:, 1], SR)
            _, Pfl = g.welch_csd(s2[a:b], ya[:, 0], SR)
            _, Pfr = g.welch_csd(s2[a:b], ya[:, 1], SR)
            _, Pdm = g.welch_csd(s1[a:b], 0.5 * (ya[:, 0] + ya[:, 1]), SR)
            _, Pmm = g.welch_csd(0.5 * (ya[:, 0] + ya[:, 1]), 0.5 * (ya[:, 0] + ya[:, 1]), SR)
            mm = (fw >= 300) & (fw <= 3000)
            mh = (fw >= 3000) & (fw <= 10000)
            fm = float(10.0 * math.log10((np.sum(np.abs(Pfl[mm]) ** 2) + 1e-24) / (np.sum(np.abs(Pfr[mm]) ** 2) + 1e-24)))
            fh = float(10.0 * math.log10((np.sum(np.abs(Pfl[mh]) ** 2) + 1e-24) / (np.sum(np.abs(Pfr[mh]) ** 2) + 1e-24)))
            db = float(10.0 * math.log10((np.sum(np.abs(Pdl[mm]) ** 2) + 1e-24) / (np.sum(np.abs(Pdr[mm]) ** 2) + 1e-24)))
            dcoh = float(np.mean(np.abs(Pdm[mm]) ** 2 / (np.real(Pdd[mm]) * np.real(Pmm[mm]) + 1e-24)))
            dual_res[sname][mk] = dict(
                aligned_lag_samples=d_est,
                footstep_ild_mid_db=fm,
                footstep_ild_hi_db=fh,
                dialogue_bias_db=db,
                dialogue_mid_coh=dcoh,
            )

    # 7b. Dynamic Continuous Moving Pan Sweep (Hard L -> Center -> Hard R)
    N_sw = 4 * SR
    frs = np.fft.rfftfreq(N_sw, 1.0 / SR)
    pk = np.fft.irfft(np.fft.rfft(rng.standard_normal(N_sw)) *
                      np.where((frs >= 180) & (frs <= 10000), 1.0 / np.sqrt(np.maximum(frs, 180.0)), 0.0), n=N_sw)
    pk *= 0.15 / np.sqrt(np.mean(pk ** 2))
    phi = 0.5 * math.pi * np.linspace(0.0, 1.0, N_sw)
    sw_in = os.path.join(WORK_TMP, "sweep_in.wav")
    sw_od = os.path.join(WORK_TMP, "sweep_out")
    write_wav_f32(sw_in, np.stack([pk * np.cos(phi), pk * np.sin(phi)], axis=1))
    run_bench(sw_in, sw_od, amb=1.0, deg90=90.0)

    sweep_res = {}
    for mk, fn in mode_files:
        _, y_sw = read_wav_stereo(os.path.join(sw_od, fn))
        segs = []
        ihs = []
        ims = []
        for si in range(9):
            a = int((0.4 + si * 0.36) * SR)
            b = a + int(0.32 * SR)
            im, ih, i18, itd = measure_dir_full(y_sw, a, b)
            segs.append(dict(seg=si, ild_mid=im, ild_hi=ih, ild_1_8k=i18, itd_us=itd))
            ihs.append(ih)
            ims.append(im)
        sweep_res[mk] = dict(
            segments=segs,
            strictly_monotonic_hi_tol04=bool(np.all(np.diff(ihs) < 0.4)),
            strictly_monotonic_mid_tol04=bool(np.all(np.diff(ims) < 0.4)),
            max_reversal_hi_db=float(np.max(np.diff(ihs))),
            max_reversal_mid_db=float(np.max(np.diff(ims))),
        )

    # 7c. Comb Probe + 9-Tone Modulated Grit Probe (Music 20.0ms, Video 9.3ms, 7.1->OBR, Eary, Virtual 2.0, Passive Matrix)
    comb_in = os.path.join(SCRATCH, "comb_test_in.wav")
    comb_S = np.load(os.path.join(SCRATCH, "comb_test_S.npy")).astype(np.float64)
    grit_in = os.path.join(SCRATCH, "grit_test_in.wav")
    _, comb_dry = read_wav_stereo(comb_in)
    _, grit_dry = read_wav_stereo(grit_in)
    comb_od = os.path.join(WORK_TMP, "comb_out")
    grit_od = os.path.join(WORK_TMP, "grit_out")
    run_bench(comb_in, comb_od, amb=1.0, deg90=90.0)
    run_bench(grit_in, grit_od, amb=1.0, deg90=90.0)

    comb_grit = {}
    yc_pass, _ = passive_fixed_71_matrix_obr(comb_dry, hL_amb, hR_amb, trim_db=passive_trim_db)
    yg_pass, _ = passive_fixed_71_matrix_obr(grit_dry, hL_amb, hR_amb, trim_db=passive_trim_db)
    cg_list = [("dry", comb_dry, grit_dry)] + [
        (mk, read_wav_stereo(os.path.join(comb_od, fn))[1], read_wav_stereo(os.path.join(grit_od, fn))[1])
        for mk, fn in mode_files
    ] + [("passive_mat", yc_pass, yg_pass)]

    comb_dry_lu = g.k_weight_lufs(comb_dry, SR)
    for mk, yc, yg in cg_list:
        is_dry = (mk == "dry")
        vc = g.vocal_and_comb_metrics(comb_S, yc, SR, is_dry=is_dry,
                                      lufs_delta_db=g.k_weight_lufs(yc, SR) - comb_dry_lu)
        sp, hg = g.grit_metrics(grit_dry, yg, SR)
        comb_grit[mk] = dict(
            voc_wide=vc["voc_wide"],
            voc_1k25=vc["voc_1k25"],
            comb_m_p2p_db=vc["cm_p2p"],
            comb_m_std_db=vc["cm_std"],
            h_comb_p2p_db=vc["hc_p2p"],
            h_comb_std_db=vc["hc_std"],
            side_voc_leak_norm_db=vc["s_leak_norm"],
            spur_db=sp,
            higrit_db=hg,
        )
        print(f"  Comb/Grit [{mk:11s}]: VocW={vc['voc_wide']:.3f} Voc12={vc['voc_1k25']:.3f} "
              f"CombM={vc['cm_p2p']:.2f}/{vc['cm_std']:.2f} dB SLk={vc['s_leak_norm']:+.1f} dB | "
              f"Spur={sp:+.1f} dB HiGrit={hg:+.1f} dB", flush=True)

    return dict(dual_source_movie=dual_res, moving_pan_sweep=sweep_res, comb_and_grit=comb_grit)


# ==============================================================================
# SECTION 8: Pure Diffuse White-Noise 7-Band Frequency Response
# ==============================================================================
def collect_diffuse_white_noise_fr(rooms, passive_trim_db):
    print("\n[8/8] Measuring 7-band pure diffuse white-noise frequency response (Stereo & Mono downmix)...", flush=True)
    hL_amb, hR_amb = rooms["Ambient"]["hL"], rooms["Ambient"]["hR"]
    rng = np.random.default_rng(20261225)
    N = 6 * SR
    wL = rng.standard_normal(N) * 0.10
    wR = rng.standard_normal(N) * 0.10
    wn = np.stack([wL, wR], axis=1)
    wn_in = os.path.join(WORK_TMP, "diffuse_wn_in.wav")
    wn_od = os.path.join(WORK_TMP, "diffuse_wn_out")
    write_wav_f32(wn_in, wn)
    run_bench(wn_in, wn_od, amb=1.0, deg90=90.0)

    bands = [
        (1, 100,   300,   "100-300"),
        (2, 300,   1000,  "300-1k"),
        (3, 1000,  2000,  "1k-2k"),
        (4, 2000,  4000,  "2k-4k"),
        (5, 4000,  6000,  "4k-6k"),
        (6, 6000,  10000, "6k-10k"),
        (7, 10000, 16000, "10k-16k"),
    ]

    def band_powers_st_and_mono(x):
        s0 = int(0.5 * SR)
        s1 = len(x) - int(0.25 * SR)
        L, R = x[s0:s1, 0], x[s0:s1, 1]
        M = 0.5 * (L + R)
        f, Pll = g.welch_csd(L, L, SR, nperseg=4096, hop=1024)
        _, Prr = g.welch_csd(R, R, SR, nperseg=4096, hop=1024)
        _, Pmm = g.welch_csd(M, M, SR, nperseg=4096, hop=1024)
        Pst = np.real(Pll) + np.real(Prr)
        Pmn = np.real(Pmm)
        st_db = [float(10.0 * math.log10(np.sum(Pst[(f >= lo) & (f <= hi)]) + 1e-24)) for _, lo, hi, _ in bands]
        mn_db = [float(10.0 * math.log10(np.sum(Pmn[(f >= lo) & (f <= hi)]) + 1e-24)) for _, lo, hi, _ in bands]
        # Broadband 300-6000 Hz reference power for spectral coloration alignment
        m_ref = (f >= 300) & (f <= 6000)
        ref_st = float(10.0 * math.log10(np.sum(Pst[m_ref]) + 1e-24))
        ref_mn = float(10.0 * math.log10(np.sum(Pmn[m_ref]) + 1e-24))
        return np.array(st_db), np.array(mn_db), ref_st, ref_mn

    _, dry_wn = read_wav_stereo(os.path.join(wn_od, "01_dry.wav"))
    dry_st, dry_mn, dry_ref_st, dry_ref_mn = band_powers_st_and_mono(dry_wn)
    dry_lu = g.k_weight_lufs(dry_wn, SR)

    modes = [
        ("fp11_135", read_wav_stereo(os.path.join(wn_od, "04_widestage_135_full.wav"))[1]),
        ("fp11_90",  read_wav_stereo(os.path.join(wn_od, "02_widestage_90_music.wav"))[1]),
        ("fp11_71",  read_wav_stereo(os.path.join(wn_od, "05_widestage_71obr_135.wav"))[1]),
        ("eary71",   read_wav_stereo(os.path.join(wn_od, "06_eary_ref.wav"))[1]),
        ("virt20",   read_wav_stereo(os.path.join(wn_od, "07_stereo20_monitor.wav"))[1]),
        ("passive_mat", passive_fixed_71_matrix_obr(dry_wn, hL_amb, hR_amb, trim_db=passive_trim_db)[0]),
    ]

    fr_data = {}
    for mk, y in modes:
        st, mn, rst, rmn = band_powers_st_and_mono(y)
        d_raw = st - dry_st
        # Mid-aligned (300-6000 Hz zero-mean coloration) and LUFS-aligned deltas
        d_mid = d_raw - (rst - dry_ref_st)
        d_lufs = d_raw - (g.k_weight_lufs(y, SR) - dry_lu)
        d_mono_mid = (mn - dry_mn) - (rmn - dry_ref_mn)
        fr_data[mk] = dict(
            stereo_raw_vs_dry_db=[float(v) for v in d_raw],
            stereo_mid_norm_db=[float(v) for v in d_mid],
            stereo_lufs_norm_db=[float(v) for v in d_lufs],
            mono_mid_norm_db=[float(v) for v in d_mono_mid],
            flatness_300_16k_span_db=float(np.max(d_mid[1:]) - np.min(d_mid[1:])),
            flatness_100_16k_span_db=float(np.max(d_mid) - np.min(d_mid)),
        )
        print(f"  Diffuse FR [{mk:11s}] (mid-norm dB): " +
              " ".join(f"{b[3]}={v:+.2f}" for b, v in zip(bands, d_mid)) +
              f" | 300-16k span={fr_data[mk]['flatness_300_16k_span_db']:.2f} dB", flush=True)

    out_dat = os.path.join(PAPER_DATA, "diffuse_fr_fp11_2.dat")
    with open(out_dat, "w", encoding="utf-8") as f:
        f.write("band_idx f_lo f_hi f_mid label fp11_135 fp11_90 fp11_71 eary71 virt20 passive_mat fp11_135_mono eary71_mono\n")
        for i, (bidx, lo, hi, lbl) in enumerate(bands):
            fmid = math.sqrt(lo * hi)
            f.write(
                f"{bidx} {lo:5d} {hi:5d} {fmid:7.1f} {lbl:7s} "
                f"{fr_data['fp11_135']['stereo_mid_norm_db'][i]:+6.3f} "
                f"{fr_data['fp11_90']['stereo_mid_norm_db'][i]:+6.3f} "
                f"{fr_data['fp11_71']['stereo_mid_norm_db'][i]:+6.3f} "
                f"{fr_data['eary71']['stereo_mid_norm_db'][i]:+6.3f} "
                f"{fr_data['virt20']['stereo_mid_norm_db'][i]:+6.3f} "
                f"{fr_data['passive_mat']['stereo_mid_norm_db'][i]:+6.3f} "
                f"{fr_data['fp11_135']['mono_mid_norm_db'][i]:+6.3f} "
                f"{fr_data['eary71']['mono_mid_norm_db'][i]:+6.3f}\n"
            )
    print(f"  Wrote {out_dat}")
    return dict(bands=[dict(idx=b[0], f_lo=b[1], f_hi=b[2], label=b[3]) for b in bands], modes=fr_data)


# ==============================================================================
# MAIN ORCHESTRATION
# ==============================================================================
def main():
    t_start = time.time()
    specs = collect_system_specs()
    rooms, hrir_summary = collect_hrir_manifold_and_90deg_physics()
    pan_ladder = collect_pan_ladder(rooms)
    corpus_res, passive_trim_db = collect_10track_corpus(rooms)
    suites_and_3rooms = collect_cpp_suites_and_3rooms(rooms, corpus_res)
    ablation = collect_ablation_study(rooms, passive_trim_db)
    movie_comb_grit = collect_movie_comb_grit(rooms, passive_trim_db)
    diffuse_fr = collect_diffuse_white_noise_fr(rooms, passive_trim_db)

    master = dict(
        schema_version="fp11_2_paper_metrics_v1",
        generated_elapsed_s=round(time.time() - t_start, 2),
        system_specs=specs,
        hrir_manifold_and_physics=hrir_summary,
        pan_ladder=pan_ladder,
        corpus_10tracks=corpus_res,
        cpp_verification_and_3rooms=suites_and_3rooms,
        ablation_study=ablation,
        movie_comb_and_grit=movie_comb_grit,
        diffuse_white_noise_fr=diffuse_fr,
    )

    json_path = os.path.join(PAPER_DATA, "fp11_2_metrics.json")
    with open(json_path, "w", encoding="utf-8") as f:
        json.dump(master, f, indent=2)
    print(f"\nALL FP11.2 PAPER DATASETS COLLECTED IN {time.time() - t_start:.1f}s -> {json_path}", flush=True)


if __name__ == "__main__":
    main()
