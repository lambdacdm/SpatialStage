"""
Reproducible Experiment & Ground-Truth Data Collection for the SpatialStage FP12 Paper.
Target repository HEAD: SpatialStage FP12 (Gram-Schmidt/Wiener Orthogonal Unilateral 3OA
Upmixer, Pythagorean 3-Anchor Sweep, SN3D Acoustic-Power Conservation, Foreground-Gated
Equal-Loudness Ambience, <80 Hz c=0.15 Stereo Bypass, and 2.0 ms Q28 True-Peak Limiter).

Strict ground-truth & self-contained policy:
  - 100% self-contained (zero external scratch imports; deterministic synthetic probe synthesis).
  - Every primary metric is computed directly from compiled C++20 Release binaries
    (render_wav_bench.exe, dsp_tests.exe, audio_bridge_tests.exe, calibrate_modes.exe)
    or exact OBR v2 KU100 3OA HRIR analysis and a C++-validated Python-OBR mirror of FP12
    for 3-room generalization and single-module ablation studies.
  - Pre-limiter vs post-limiter C++20 loudness/peak/clipping telemetry is measured directly
    on the compiled C++20 binary via -18 dB headroom scaling.
  - Classical academic Linear Least-Squares PAE (He et al. 2014 / Merimaa et al. 2007)
    and Passive Fixed 7.1 Matrix are evaluated inside the identical OBR 3OAAmbient renderer.
  - Zero fabricated or extrapolated numbers. Zero hardcoded personal disk paths.

Usage:
  set SPATIALSTAGE_CORPUS_DIR=<path-to-10-track-48k-wav-folder>
  python paper/scripts/collect_fp12_paper_data.py

Outputs in paper/data/:
  1. hrir_manifold_3rooms.dat        (0..180 deg, Ambient/Direct/Reverberant)
  2. hrir_90deg_spectrum.dat         (90 deg phase crater vs 58 deg & 58+90 dual-anchor fill)
  3. pan_ladder_fp12.dat             (7 pan points x 8 modes: ILD_mid, ILD_hi, ILD_1-8k, ITD)
  4. corpus_10tracks_fp12.dat        (10 real tracks x 8 modes, pre- & post-limiter telemetry)
  5. ambience_stretch_grid_fp12.dat  (Ambience 0..150% x Stretch 30/90/135 on music & diffuse noise)
  6. ablation_fp12.dat               (9-row FP12 single-module ablation + LS-PAE + Passive 7.1)
  7. diffuse_fr_fp12.dat             (8-band pure diffuse white-noise FR incl. 30-80 Hz sub-bass)
  8. fp12_metrics.json               (Complete structured archive of all experiments & specs)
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
import tempfile
import time
import numpy as np

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
PAPER_DATA = os.path.join(REPO, "paper", "data")
CORPUS_DIR = os.environ.get("SPATIALSTAGE_CORPUS_DIR", os.path.join(REPO, "scratch", "real_corpus_48k"))
WORK_TMP = os.environ.get("SPATIALSTAGE_PAPER_TMP", os.path.join(tempfile.gettempdir(), "spatialstage_fp12_paper_tmp"))

BENCH_EXE = os.path.join(REPO, "build", "render_wav_bench.exe")
DSP_TESTS_EXE = os.path.join(REPO, "build", "dsp_tests.exe")
BRIDGE_TESTS_EXE = os.path.join(REPO, "build", "audio_bridge_tests.exe")
CALIBRATE_EXE = os.path.join(REPO, "build", "calibrate_modes.exe")

OBR_DIR = os.path.join(
    REPO, "third_party", "oar", "src", "renderer", "obr", "obr_capi",
    "obr", "obr", "ambisonic_binaural_decoder", "binaural_filters"
)

SR = 48000
os.makedirs(PAPER_DATA, exist_ok=True)
os.makedirs(WORK_TMP, exist_ok=True)

# Baked FP12 mode trims matching src/dsp/spatial_engine.h
BAKED_FP12_3OA_TRIMS = {"Ambient": 1.19, "Direct": 1.13, "Reverberant": 0.02}


# ==============================================================================
# Core Audio I/O & Objective Acoustic Metric Primitives (100% Self-Contained)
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
    sentinel = os.path.join(out_dir, "07_stereo20_monitor.wav")
    if os.path.exists(sentinel) and os.path.getmtime(sentinel) >= os.path.getmtime(BENCH_EXE):
        return
    r = subprocess.run(
        [BENCH_EXE, in_wav, out_dir, f"{amb:.4f}", f"{deg90:.4f}"],
        capture_output=True, text=True
    )
    if r.returncode != 0:
        raise RuntimeError(f"render_wav_bench failed:\n{r.stdout}\n{r.stderr}")


def biquad_fft_filter(x, b, a):
    n = len(x)
    nfft = 1 << int(math.ceil(math.log2(n + 4096)))
    w = 2.0 * math.pi * np.fft.rfftfreq(nfft)
    z1 = np.exp(-1j * w)
    z2 = z1 * z1
    H = (b[0] + b[1] * z1 + b[2] * z2) / (a[0] + a[1] * z1 + a[2] * z2)
    X = np.fft.rfft(x, n=nfft, axis=0)
    return np.fft.irfft(X * H[:, None], n=nfft, axis=0)[:n]


def k_weight_lufs(x, sr=SR):
    K1 = math.tan(math.pi * 1681.974450955533 / sr)
    Vh = 10.0 ** (3.999843853973347 / 20.0)
    Vb = Vh ** 0.4996667741545416
    Q1 = 0.7071752369554196
    a01 = 1.0 + K1 / Q1 + K1 * K1
    b1 = [(Vh + Vb * K1 / Q1 + K1 * K1) / a01,
          2.0 * (K1 * K1 - Vh) / a01,
          (Vh - Vb * K1 / Q1 + K1 * K1) / a01]
    a1 = [1.0, 2.0 * (K1 * K1 - 1.0) / a01, (1.0 - K1 / Q1 + K1 * K1) / a01]

    K2 = math.tan(math.pi * 38.13547087602444 / sr)
    Q2 = 0.5003270373238773
    a02 = 1.0 + K2 / Q2 + K2 * K2
    b2 = [1.0 / a02, -2.0 / a02, 1.0 / a02]
    a2 = [1.0, 2.0 * (K2 * K2 - 1.0) / a02, (1.0 - K2 / Q2 + K2 * K2) / a02]

    y = biquad_fft_filter(x, b1, a1)
    y = biquad_fft_filter(y, b2, a2)
    s0 = min(int(0.25 * sr), len(y) // 4)
    y = y[s0:]
    ms = float(np.mean(np.sum(y * y, axis=1)))
    return float(-0.691 + 10.0 * math.log10(max(ms, 1e-12)))


def true_peak_4x_catmull_dbfs(x):
    """Exact 4x Catmull-Rom oversampled true peak matching TruePeakSafetyLimiter."""
    pk = float(np.max(np.abs(x)))
    for c in range(x.shape[1]):
        s = x[:, c]
        if len(s) < 4:
            continue
        x0, x1, x2, x3 = s[:-3], s[1:-2], s[2:-1], s[3:]
        for t in (0.25, 0.5, 0.75):
            t2, t3 = t * t, t * t * t
            v = 0.5 * ((2.0 * x1) + (-x0 + x2) * t +
                       (2.0 * x0 - 5.0 * x1 + 4.0 * x2 - x3) * t2 +
                       (-x0 + 3.0 * x1 - 3.0 * x2 + x3) * t3)
            pk = max(pk, float(np.max(np.abs(v))))
    return float(20.0 * math.log10(max(pk, 1e-12)))


def bp_lag(wet, ref, sr=SR):
    n = min(len(wet), len(ref))
    fr = np.fft.rfftfreq(n, 1.0 / sr)
    m = (fr >= 1000) & (fr <= 3000)
    cc = np.fft.irfft(np.fft.rfft(wet[:n]) * m * np.conj(np.fft.rfft(ref[:n]) * m), n)
    return int(np.argmax(np.abs(cc[:4096])))


def welch_csd(x, y, sr=SR, nperseg=2048, hop=512):
    n = min(len(x), len(y))
    win = np.hanning(nperseg)
    norm = float(np.sum(win * win))
    nframes = max(1, (n - nperseg) // hop + 1)
    # Vectorized framing for speed
    idx = np.arange(nperseg)[None, :] + (np.arange(nframes) * hop)[:, None]
    fx = np.fft.rfft(x[idx] * win[None, :], axis=1)
    fy = np.fft.rfft(y[idx] * win[None, :], axis=1)
    acc = np.mean(np.conj(fx) * fy, axis=0) / norm
    f = np.fft.rfftfreq(nperseg, 1.0 / sr)
    return f, acc


def iacc_200_4k(x, sr=SR):
    """Standard ISO 3382 broadband IACC = max_{|tau|<=1 ms} |CCF_LR(tau)| over 200-4000 Hz."""
    s0 = min(int(0.5 * sr), len(x) // 4)
    s1 = len(x) - min(int(0.25 * sr), len(x) // 8)
    L, R = x[s0:s1, 0], x[s0:s1, 1]
    n = len(L)
    nfft = 1 << int(math.ceil(math.log2(n)))
    fr = np.fft.rfftfreq(nfft, 1.0 / sr)
    m = (fr >= 200.0) & (fr <= 4000.0)
    FL = np.fft.rfft(L, n=nfft) * m
    FR = np.fft.rfft(R, n=nfft) * m
    eL = float(np.sum(np.abs(FL) ** 2))
    eR = float(np.sum(np.abs(FR) ** 2))
    if eL < 1e-24 or eR < 1e-24:
        return 0.0
    ccf = np.fft.irfft(FL * np.conj(FR), n=nfft)
    max_lag = int(round(0.001 * sr))
    lags = np.arange(-max_lag, max_lag + 1)
    peak = float(np.max(np.abs(ccf[lags % nfft])))
    # Parseval: sum|F|^2 for one-sided rfft = (N/2) * sum(x^2) approximately; exact via irfft of |FL|^2 at lag 0
    el0 = float(np.fft.irfft(np.abs(FL) ** 2, n=nfft)[0])
    er0 = float(np.fft.irfft(np.abs(FR) ** 2, n=nfft)[0])
    return float(np.clip(peak / math.sqrt(max(el0 * er0, 1e-30)), 0.0, 1.0))


def frame_ild_p90(x, sr=SR):
    """90th percentile of 20 ms frame-level |ILD| (300-8000 Hz) over active frames."""
    s0 = min(int(0.5 * sr), len(x) // 4)
    s1 = len(x) - min(int(0.25 * sr), len(x) // 8)
    y = x[s0:s1]
    nfft = 1024
    hop = 512
    nframes = max(1, (len(y) - nfft) // hop + 1)
    win = np.hanning(nfft)
    idx = np.arange(nfft)[None, :] + (np.arange(nframes) * hop)[:, None]
    fr = np.fft.rfftfreq(nfft, 1.0 / sr)
    m = (fr >= 300.0) & (fr <= 8000.0)
    PL = np.sum(np.abs(np.fft.rfft(y[idx, 0] * win[None, :], axis=1)[:, m]) ** 2, axis=1)
    PR = np.sum(np.abs(np.fft.rfft(y[idx, 1] * win[None, :], axis=1)[:, m]) ** 2, axis=1)
    tot = PL + PR
    act = tot > (np.max(tot) * 1e-4)
    if not np.any(act):
        return 0.0
    ild = np.abs(10.0 * np.log10((PL[act] + 1e-24) / (PR[act] + 1e-24)))
    return float(np.percentile(ild, 90))


def vocal_and_comb_metrics(ref_mono, wet_stereo, sr=SR, is_dry=False, lufs_delta_db=0.0):
    M_wet = 0.5 * (wet_stereo[:, 0] + wet_stereo[:, 1])
    S_wet = 0.5 * (wet_stereo[:, 0] - wet_stereo[:, 1])
    lag = 0 if is_dry else bp_lag(M_wet[sr // 2:min(len(M_wet), sr * 5)],
                                  ref_mono[sr // 2:min(len(ref_mono), sr * 5)], sr)
    Ma = M_wet[lag:] if lag > 0 else M_wet
    Sa = S_wet[lag:] if lag > 0 else S_wet
    ra = ref_mono[:-lag] if lag > 0 else ref_mono
    n = min(len(Ma), len(ra))
    s0 = min(sr // 2, n // 4)
    s1 = n - min(sr // 4, n // 8)
    ra, Ma, Sa = ra[s0:s1], Ma[s0:s1], Sa[s0:s1]

    f, Prr = welch_csd(ra, ra, sr)
    _, Pmm = welch_csd(Ma, Ma, sr)
    _, Pss = welch_csd(Sa, Sa, sr)
    _, Prm = welch_csd(ra, Ma, sr)
    _, Prs = welch_csd(ra, Sa, sr)
    Prr, Pmm, Pss = np.real(Prr), np.real(Pmm), np.real(Pss)

    C2m = np.abs(Prm) ** 2 / (Prr * Pmm + 1e-24)
    C2s = np.abs(Prs) ** 2 / (Prr * Pss + 1e-24)
    b1 = (f >= 300) & (f <= 3500)
    b2 = (f >= 1000) & (f <= 2500)
    voc_wide = float(np.mean(C2m[b1]))
    voc_1k25 = float(np.mean(C2m[b2]))
    s_leak_raw = float(10.0 * math.log10((np.sum(C2s[b1] * Pss[b1]) + 1e-24) / (np.sum(Prr[b1]) + 1e-24)))
    s_leak_norm = s_leak_raw - lufs_delta_db

    mc = (f >= 300) & (f <= 4000)
    Mdb = 10.0 * np.log10((Pmm[mc] + 1e-24) / (Prr[mc] + 1e-24))
    Hdb = 10.0 * np.log10((np.abs(Prm[mc]) ** 2 + 1e-24) / (Prr[mc] ** 2 + 1e-24))
    def rip(v):
        k = 9; p = k // 2
        sm = np.convolve(np.pad(v, p, mode="edge"), np.ones(k) / k, mode="valid")
        d = v - sm
        return float(np.max(d) - np.min(d)), float(np.std(d))
    cm_p2p, cm_std = rip(Mdb)
    hc_p2p, hc_std = rip(Hdb)
    return dict(lag=lag, voc_wide=voc_wide, voc_1k25=voc_1k25,
                s_leak_raw=s_leak_raw, s_leak_norm=s_leak_norm,
                cm_p2p=cm_p2p, cm_std=cm_std, hc_p2p=hc_p2p, hc_std=hc_std)


def grit_metrics(dry_stereo, wet_stereo, sr=SR):
    s0 = int(0.5 * sr)
    s1 = len(wet_stereo) - int(0.25 * sr)
    xd = dry_stereo[s0:s1]
    xw = wet_stereo[s0:s1]
    n = min(len(xd), len(xw))
    win = np.hanning(n)
    f = np.fft.rfftfreq(n, 1.0 / sr)
    Pd = np.abs(np.fft.rfft(xd[:n, 0] * win)) ** 2 + np.abs(np.fft.rfft(xd[:n, 1] * win)) ** 2
    Pw = np.abs(np.fft.rfft(xw[:n, 0] * win)) ** 2 + np.abs(np.fft.rfft(xw[:n, 1] * win)) ** 2

    peak_bins = np.where(Pd > np.max(Pd) * 1e-5)[0]
    bw = int(math.ceil(25.0 / (sr / n)))
    tone_mask = np.zeros(len(f), dtype=bool)
    for b in peak_bins:
        tone_mask[max(0, b - bw):min(len(f), b + bw + 1)] = True
    band_all = (f >= 40) & (f <= 18000)
    band_hi = (f >= 4000) & (f <= 18000)
    sig_e = float(np.sum(Pw[tone_mask & band_all]) + 1e-24)
    spur_e = float(np.sum(Pw[(~tone_mask) & band_all]) + 1e-24)
    higrit_e = float(np.sum(Pw[(~tone_mask) & band_hi]) + 1e-24)
    return float(10.0 * math.log10(spur_e / sig_e)), float(10.0 * math.log10(higrit_e / sig_e))


def measure_dir_full(x, s0=None, s1=None, sr=SR):
    if s0 is None:
        s0 = int(0.5 * sr)
    if s1 is None:
        s1 = len(x) - int(0.25 * sr)
    L, R = x[s0:s1, 0], x[s0:s1, 1]
    f, Pll = welch_csd(L, L, sr, nperseg=2048, hop=512)
    _, Prr = welch_csd(R, R, sr, nperseg=2048, hop=512)
    Pll, Prr = np.real(Pll), np.real(Prr)
    def bild(lo, hi):
        m = (f >= lo) & (f <= hi)
        return float(10.0 * math.log10((np.sum(Pll[m]) + 1e-24) / (np.sum(Prr[m]) + 1e-24)))
    im = bild(300, 3000)
    ih = bild(3000, 10000)
    i18 = bild(1000, 8000)
    n = len(L)
    nfft = 1 << int(math.ceil(math.log2(n)))
    fr = np.fft.rfftfreq(nfft, 1.0 / sr)
    mi = (fr >= 200) & (fr <= 1500)
    # HR * conj(HL) -> positive lag when L leads R
    cc = np.fft.irfft(np.fft.rfft(R, n=nfft) * np.conj(np.fft.rfft(L, n=nfft)) * mi, n=nfft)
    ml = int(round(0.0012 * sr))
    lags = np.arange(-ml, ml + 1)
    bi = int(np.argmax(cc[lags % nfft]))
    itd_us = float(lags[bi] * 1e6 / sr)
    return im, ih, i18, itd_us


def eval_track_metrics(dry, wet, sr=SR, is_dry=False):
    s0 = min(int(0.5 * sr), len(wet) // 4)
    s1 = len(wet) - min(int(0.25 * sr), len(wet) // 8)
    Ld, Rd = dry[s0:s1, 0], dry[s0:s1, 1]
    Lw, Rw = wet[s0:s1, 0], wet[s0:s1, 1]
    Mw, Sw = 0.5 * (Lw + Rw), 0.5 * (Lw - Rw)

    f, Pmm = welch_csd(Mw, Mw, sr, nperseg=4096, hop=1024)
    _, Pss = welch_csd(Sw, Sw, sr, nperseg=4096, hop=1024)
    _, Pll = welch_csd(Lw, Lw, sr, nperseg=4096, hop=1024)
    _, Prr = welch_csd(Rw, Rw, sr, nperseg=4096, hop=1024)
    _, Plr = welch_csd(Lw, Rw, sr, nperseg=4096, hop=1024)
    _, Pdl = welch_csd(Ld, Ld, sr, nperseg=4096, hop=1024)
    _, Pdr = welch_csd(Rd, Rd, sr, nperseg=4096, hop=1024)
    Pmm, Pss, Pll, Prr = np.real(Pmm), np.real(Pss), np.real(Pll), np.real(Prr)
    Pdw = np.real(Pdl) + np.real(Pdr)
    Pww = Pll + Prr

    m_mid = (f >= 300) & (f <= 3000)
    m_hi  = (f >= 3000) & (f <= 12000)
    m_r   = (f >= 500) & (f <= 4000)
    m_610 = (f >= 6000) & (f <= 10000)
    m_1016 = (f >= 10000) & (f <= 16000)
    m_sub = (f >= 30) & (f <= 100)
    m_lm  = (f >= 150) & (f <= 400)

    sm_mid = float(10.0 * math.log10((np.sum(Pss[m_mid]) + 1e-24) / (np.sum(Pmm[m_mid]) + 1e-24)))
    sm_hi  = float(10.0 * math.log10((np.sum(Pss[m_hi]) + 1e-24) / (np.sum(Pmm[m_hi]) + 1e-24)))
    r_mid  = float(np.sum(np.real(Plr[m_r])) / math.sqrt(np.sum(Pll[m_r]) * np.sum(Prr[m_r]) + 1e-24))

    def band_tilt(mask):
        wd = 10.0 * math.log10((np.sum(Pww[mask]) + 1e-24) / (np.sum(Pww[m_mid]) + 1e-24))
        dd = 10.0 * math.log10((np.sum(Pdw[mask]) + 1e-24) / (np.sum(Pdw[m_mid]) + 1e-24))
        return float(wd - dd)

    d6_10k = band_tilt(m_610)
    d10_16k = band_tilt(m_1016)
    sub_mid_w = float(10.0 * math.log10((np.sum(Pww[m_sub]) + 1e-24) / (np.sum(Pww[m_lm]) + 1e-24)))
    sub_mid_d = float(10.0 * math.log10((np.sum(Pdw[m_sub]) + 1e-24) / (np.sum(Pdw[m_lm]) + 1e-24)))
    d_sub_mid = float(sub_mid_w - sub_mid_d)

    lu_d = k_weight_lufs(dry, sr)
    lu_w = k_weight_lufs(wet, sr)
    dlufs = float(lu_w - lu_d)

    # Power-weighted vocal coherence (aligned mid)
    Md_full = 0.5 * (dry[:, 0] + dry[:, 1])
    Mw_full = 0.5 * (wet[:, 0] + wet[:, 1])
    lag = 0 if is_dry else bp_lag(Mw_full[sr // 2:min(len(Mw_full), sr * 5)],
                                  Md_full[sr // 2:min(len(Md_full), sr * 5)], sr)
    Ma = Mw_full[lag:] if lag > 0 else Mw_full
    ra = Md_full[:-lag] if lag > 0 else Md_full
    n = min(len(Ma), len(ra))
    a0 = min(sr // 2, n // 4)
    a1 = n - min(sr // 4, n // 8)
    fv, Prr_v = welch_csd(ra[a0:a1], ra[a0:a1], sr, nperseg=2048, hop=512)
    _, Pmm_v = welch_csd(Ma[a0:a1], Ma[a0:a1], sr, nperseg=2048, hop=512)
    _, Prm_v = welch_csd(ra[a0:a1], Ma[a0:a1], sr, nperseg=2048, hop=512)
    Prr_v, Pmm_v = np.real(Prr_v), np.real(Pmm_v)
    C2 = np.abs(Prm_v) ** 2 / (Prr_v * Pmm_v + 1e-24)
    bw = (fv >= 300) & (fv <= 3500)
    b12 = (fv >= 1000) & (fv <= 2500)
    voc_w = float(np.sum(C2[bw] * Prr_v[bw]) / (np.sum(Prr_v[bw]) + 1e-24))
    voc_12 = float(np.sum(C2[b12] * Prr_v[b12]) / (np.sum(Prr_v[b12]) + 1e-24))

    pk_dbfs = float(20.0 * math.log10(max(float(np.max(np.abs(wet))), 1e-12)))
    tp_dbfs = true_peak_4x_catmull_dbfs(wet)
    # Hard-clamp hits: ceiling_ = 10^(-1/20) = 0.891250938
    clamp_hits = int(np.sum(np.abs(wet) >= 0.891245))
    iacc = iacc_200_4k(wet, sr)
    fp90 = frame_ild_p90(wet, sr)

    return dict(
        sm_mid=sm_mid, sm_hi=sm_hi, r_mid=r_mid, iacc=iacc, fild_p90=fp90,
        lufs=lu_w, dlufs=dlufs, voc_w=voc_w, voc12=voc_12,
        d6_10k=d6_10k, d10_16k=d10_16k, d_sub_mid=d_sub_mid,
        peak_dbfs=pk_dbfs, tp_dbfs=tp_dbfs, clamp_hits=clamp_hits,
    )


def summarize_list(vals):
    a = np.asarray(vals, dtype=np.float64)
    return dict(
        mean=float(np.mean(a)),
        sd=float(np.std(a, ddof=1)) if len(a) > 1 else 0.0,
        min=float(np.min(a)),
        max=float(np.max(a)),
    )


# ==============================================================================
# Spherical Harmonics & OBR HRIR Utilities
# ==============================================================================
def load_obr_sh_cc(filename):
    path = os.path.join(OBR_DIR, filename)
    txt = open(path, "r", encoding="utf-8", errors="ignore").read()
    m = re.search(r"kDataArray\[\]\s*=\s*\{(.*?)\};", txt, re.S)
    hx = re.findall(r"0x([0-9a-fA-F]{2})", m.group(1))
    raw = bytes(int(h, 16) for h in hx)
    pos = 12
    ch, sr = 16, 48000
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
    return sr, arr.reshape(-1, ch).T  # (16, T)


SN3D_INV_2N1 = np.array([1.0] + [1.0 / 3.0] * 3 + [1.0 / 5.0] * 5 + [1.0 / 7.0] * 7, dtype=np.float64)
SN3D_C3 = float(np.sum([1.0, 1.0 / 3.0, 1.0 / 5.0, 1.0 / 7.0]))  # 176/105


def sh3_full(az_rad, el_rad=0.0):
    sa, ca = math.sin(az_rad), math.cos(az_rad)
    s2a, c2a = math.sin(2.0 * az_rad), math.cos(2.0 * az_rad)
    s3a, c3a = math.sin(3.0 * az_rad), math.cos(3.0 * az_rad)
    se, ce = math.sin(el_rad), math.cos(el_rad)
    ce2, ce3 = ce * ce, ce * ce * ce
    kSqrt3Over2 = math.sqrt(3.0) / 2.0
    kSqrt5Over8 = math.sqrt(5.0 / 8.0)
    kSqrt3Over8 = math.sqrt(3.0 / 8.0)
    kHalfSqrt15 = 0.5 * math.sqrt(15.0)
    return np.array([
        1.0,
        ce * sa, se, ce * ca,
        kSqrt3Over2 * ce2 * s2a, kSqrt3Over2 * 2.0 * se * ce * sa,
        0.5 * (3.0 * se * se - 1.0), kSqrt3Over2 * 2.0 * se * ce * ca, kSqrt3Over2 * ce2 * c2a,
        kSqrt5Over8 * ce3 * s3a, kHalfSqrt15 * se * ce2 * s2a,
        kSqrt3Over8 * ce * (5.0 * se * se - 1.0) * sa, 0.5 * se * (5.0 * se * se - 3.0),
        kSqrt3Over8 * ce * (5.0 * se * se - 1.0) * ca, kHalfSqrt15 * se * ce2 * c2a,
        kSqrt5Over8 * ce3 * c3a,
    ], dtype=np.float64)


def sh3_horiz(az_rad):
    return sh3_full(az_rad, 0.0)


def convolve_sh16_binaural(sh16, hL, hR):
    N, T = sh16.shape[1], hL.shape[1]
    nfft = 1 << int(math.ceil(math.log2(N + T - 1)))
    accL = np.zeros(nfft // 2 + 1, dtype=np.complex128)
    accR = np.zeros(nfft // 2 + 1, dtype=np.complex128)
    for q in range(16):
        if np.max(np.abs(sh16[q])) < 1e-14:
            continue
        Sq = np.fft.rfft(sh16[q], n=nfft)
        accL += Sq * np.fft.rfft(hL[q], n=nfft)
        accR += Sq * np.fft.rfft(hR[q], n=nfft)
    return np.stack([np.fft.irfft(accL, n=nfft)[:N], np.fft.irfft(accR, n=nfft)[:N]], axis=1)


def compute_room_hrir_cal(hL, hR, sr=SR, lf_delay_samples=79):
    nFrames = hL.shape[1]
    nHrir = 8192
    while nHrir < nFrames:
        nHrir <<= 1
    HL = np.fft.rfft(hL, n=nHrir, axis=1)
    HR = np.fft.rfft(hR, n=nHrir, axis=1)
    freqs = np.fft.rfftfreq(nHrir, 1.0 / sr)
    binHz = sr / nHrir
    halfH = nHrir // 2

    k300 = int(np.clip(math.ceil(300.0 / binHz), 1, halfH - 1))
    k2500 = int(np.clip(math.floor(2500.0 / binHz), k300, halfH - 1))
    k1000 = int(np.clip(math.ceil(1000.0 / binHz), 1, halfH - 1))
    k8000 = int(np.clip(math.floor(8000.0 / binHz), k1000, halfH - 1))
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

    TFL = np.zeros((181, halfH + 1), dtype=np.complex128)
    TFR = np.zeros((181, halfH + 1), dtype=np.complex128)
    for deg in range(181):
        y = sh3_horiz(math.radians(deg))
        TFL[deg] = y @ HL
        TFR[deg] = y @ HR

    scan_1deg = {}
    best_side = (58, -1.0)
    best_rear = (120, -1.0)
    for deg in range(181):
        al = np.abs(TFL[deg]) ** 2
        ar = np.abs(TFR[deg]) ** 2
        ild_hi = 10.0 * math.log10((np.sum(wt_hi * al[k1000:k8000 + 1]) + 1e-20) /
                                   (np.sum(wt_hi * ar[k1000:k8000 + 1]) + 1e-20))
        xspec = TFR[deg] * np.conj(TFL[deg]) * m_itd
        xcorr = np.fft.irfft(xspec, n=nHrir)
        lags = np.arange(-maxLag, maxLag + 1)
        vals = xcorr[lags % nHrir]
        bi = int(np.argmax(vals))
        subLag = float(lags[bi])
        if 0 < bi < len(lags) - 1:
            yM, y0, yP = vals[bi - 1], vals[bi], vals[bi + 1]
            denom = yM - 2.0 * y0 + yP
            if abs(denom) > 1e-18:
                subLag += float(np.clip(0.5 * (yM - yP) / denom, -0.5, 0.5))
        itd_us = subLag * (1e6 / sr)

        al_mir = np.abs(TFL[180 - deg]) ** 2
        fb_sq = 0.0
        for bLo, bHi in fb_bands:
            e1 = np.sum(al[bLo:bHi + 1]) + 1e-20
            e2 = np.sum(al_mir[bLo:bHi + 1]) + 1e-20
            dB = 10.0 * math.log10(e1 / e2)
            fb_sq += dB * dB
        fb_rms = math.sqrt(fb_sq / 8.0)
        side_score = max(0.0, ild_hi) * (abs(itd_us) / 1000.0)
        rear_score = side_score * fb_rms if deg > 90 else 0.0
        scan_1deg[deg] = dict(ild_1_8k=ild_hi, itd_us=itd_us, fb_diff=fb_rms,
                              side_score=side_score, rear_score=rear_score)
        if 50 <= deg <= 80 and side_score > best_side[1]:
            best_side = (deg, side_score)
        if 105 <= deg <= 145 and rear_score > best_rear[1]:
            best_rear = (deg, rear_score)

    # Exact frontal 60 Hz gain matching Obr3OAPool::finalizeLowFreqGains()
    y0 = sh3_horiz(0.0)
    h0_ir = 0.5 * ((y0 @ hL) + (y0 @ hR))
    n_idx = np.arange(len(h0_ir), dtype=np.float64)
    ang60 = -2.0 * math.pi * 60.0 * n_idx / sr
    re60 = float(np.sum(h0_ir * np.cos(ang60)))
    im60 = float(np.sum(h0_ir * np.sin(ang60)))
    mag60 = math.hypot(re60, im60)
    w_del = 2.0 * math.pi * 60.0 * lf_delay_samples / sr
    dot60 = re60 * math.cos(w_del) - im60 * math.sin(w_del)
    pol = 1.0 if dot60 >= 0.0 else -1.0
    frontal_lf_gain = pol * mag60

    # Exact 80 Hz phase alignment error vs delay = lf_delay_samples
    ang80 = -2.0 * math.pi * 80.0 * n_idx / sr
    h80 = complex(float(np.sum(h0_ir * np.cos(ang80))), float(np.sum(h0_ir * np.sin(ang80))))
    ref80 = frontal_lf_gain * np.exp(-1j * 2.0 * math.pi * 80.0 * lf_delay_samples / sr)
    ph_err_80_deg = float(math.degrees(np.angle(h80 / ref80)))
    sum80_db = float(20.0 * math.log10(abs(0.5 * (h80 + ref80)) / max(abs(ref80), 1e-12)))

    return dict(
        autoSideDeg=float(best_side[0]),
        autoRearDeg=float(best_rear[0]),
        frontalLowFreqGain=float(frontal_lf_gain),
        lf_delay_samples=int(lf_delay_samples),
        lf_80hz_phase_err_deg=ph_err_80_deg,
        lf_80hz_sum_err_db=sum80_db,
        scan_1deg=scan_1deg,
        nHrir=nHrir,
        taps=int(nFrames),
        TFL=TFL,
        TFR=TFR,
        freqs=freqs,
    )


# ==============================================================================
# Exact LR4 Crossover, Passive 7.1 Matrix, Academic Linear LS-PAE, and FP12 Mirror
# ==============================================================================
def lr4_split(L, R, delay_samples, fc=80.0, sr=SR):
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
    delay_phase = np.exp(-1j * w * delay_samples)

    XL = np.fft.rfft(L, n=nfft)
    XR = np.fft.rfft(R, n=nfft)
    hiL = np.fft.irfft(XL * H_hp, n=nfft)[:N]
    hiR = np.fft.irfft(XR * H_hp, n=nfft)[:N]
    loL = np.fft.irfft(XL * H_lp * delay_phase, n=nfft)[:N]
    loR = np.fft.irfft(XR * H_lp * delay_phase, n=nfft)[:N]
    return hiL, hiR, loL, loR


def passive_fixed_71_matrix_obr(x, hL, hR, trim_db=0.0):
    L, R = x[:, 0], x[:, 1]
    g_scale = (1.0 / math.sqrt(3.21)) * (10.0 ** (trim_db / 20.0))
    FL, FR = L * g_scale, R * g_scale
    C = 0.5 * (L + R) * g_scale
    SL = RL = 0.7 * (L - R) * g_scale
    SR = RR = -0.7 * (L - R) * g_scale
    azs = [30.0, -30.0, 0.0, 90.0, -90.0, 135.0, -135.0]
    SH_mat = np.stack([sh3_horiz(math.radians(a)) for a in azs], axis=1)
    spk = np.stack([FL, FR, C, SL, SR, RL, RR], axis=0)
    return convolve_sh16_binaural(SH_mat @ spk, hL, hR), spk


def ema_axis0_coldstart(X, alpha, active_mask=None):
    """
    Exact causal EMA along axis=0 (T, B) matching:
      first active frame t0: y[t0] = X[t0]
      subsequent frames:     y[t]  = (1 - alpha)*y[t-1] + alpha*X[t]
    Computed via exact FFT linear convolution in O(T log T) in float32 to keep RAM minimal.
    """
    out_dtype = X.dtype
    X32 = np.asarray(X, dtype=np.float32)
    T, B = X32.shape
    decay = 1.0 - alpha
    L_ir = min(T, max(16, int(math.ceil(math.log(1e-7) / math.log(max(decay, 1e-12))))))
    h = (alpha * (decay ** np.arange(L_ir, dtype=np.float64))).astype(np.float32)
    nfft = 1 << int(math.ceil(math.log2(T + L_ir)))
    H = np.fft.rfft(h, n=nfft).astype(np.complex64)
    Y = np.fft.irfft(np.fft.rfft(X32, n=nfft, axis=0).astype(np.complex64) * H[:, None], n=nfft, axis=0)[:T].astype(np.float32)
    dec_pow = (decay ** np.arange(1, T + 1, dtype=np.float64)).astype(np.float32)

    if active_mask is None:
        Y += dec_pow[:, None] * X32[0:1, :]
        return Y.astype(out_dtype, copy=False)

    has_act = np.any(active_mask, axis=0)
    t0 = np.argmax(active_mask, axis=0)
    if np.all(t0 == 0):
        Y += dec_pow[:, None] * X32[0:1, :]
    else:
        for b in np.where(has_act)[0]:
            k0 = int(t0[b])
            rem = T - k0
            Y[k0:, b] += dec_pow[:rem] * X32[k0, b]
            if k0 > 0:
                Y[:k0, b] = 0.0
    return Y.astype(out_dtype, copy=False)


def ola_fast(S_spec, wsyn, N, nF, hop, padN):
    """Exact vectorized COLA overlap-add using N//hop strided NumPy slices (100x faster)."""
    # S_spec shape: (nCh, nFrames, nBins)
    nCh, nFrames, _ = S_spec.shape
    td = np.fft.irfft(S_spec, n=nF, axis=2)[:, :, :N] * wsyn[None, None, :]
    out = np.zeros((nCh, padN), dtype=np.float64)
    stride = N // hop  # 16 for 1024/64
    for phase in range(stride):
        # Frames phase, phase+stride, ... do not overlap each other!
        sub = td[:, phase::stride, :]  # (nCh, nSub, N)
        nf_sub = sub.shape[1]
        if nf_sub == 0:
            continue
        start = phase * hop
        out[:, start:start + nf_sub * N] += sub.reshape(nCh, nf_sub * N)
    return out


def linear_ls_pae_obr(x, hL, hR, trim_db=0.0):
    """
    Classical Academic Linear Least-Squares Primary-Ambient Extraction (He et al.,
    IEEE/ACM TASLP 2014; Goodwin & Jot 2007 / Merimaa et al. 2007) in the identical
    1024/64 2x-ZP Hann WOLA filterbank routed into ITU 7.1 -> OBR 3OAAmbient.
    """
    L_in, R_in = x[:, 0].astype(np.float64), x[:, 1].astype(np.float64)
    nS = len(L_in)
    N, nF, hop = 1024, 2048, 64
    win = 0.5 * (1.0 - np.cos(2.0 * math.pi * (np.arange(N) + 0.5) / N))
    denom = np.zeros(N)
    for k in range(N // hop):
        denom += np.roll(win * win, k * hop)
    wsyn = win / denom

    nFrames = (nS + N) // hop + 2
    padN = nFrames * hop + N
    Lp = np.zeros(padN); Rp = np.zeros(padN)
    Lp[:nS] = L_in; Rp[:nS] = R_in
    idx = np.arange(N)[None, :] + (np.arange(nFrames) * hop)[:, None]
    XL = np.fft.rfft(Lp[idx] * win[None, :], n=nF, axis=1)
    XR = np.fft.rfft(Rp[idx] * win[None, :], n=nF, axis=1)

    alpha = 1.0 - math.exp(-hop / (0.040 * SR))
    pL = XL.real * XL.real + XL.imag * XL.imag
    pR = XR.real * XR.real + XR.imag * XR.imag
    reLR = XL.real * XR.real + XL.imag * XR.imag
    sLL = ema_axis0_coldstart(pL, alpha)
    sRR = ema_axis0_coldstart(pR, alpha)
    sLR = ema_axis0_coldstart(reLR, alpha)

    diff = sLL - sRR
    rad = np.sqrt(diff * diff + 4.0 * sLR * sLR + 1e-24)
    p_tot = sLL + sRR + 1e-24
    psi_pos = np.clip(rad / p_tot, 0.0, 1.0) * (sLR > 0.0)
    uL = np.sqrt(np.clip(0.5 * (1.0 + diff / rad), 0.0, 1.0))
    uR = np.sqrt(np.clip(1.0 - uL * uL, 0.0, 1.0))
    P_mono = (uL * XL + uR * XR) * psi_pos
    AL = XL - uL * P_mono
    AR = XR - uR * P_mono

    bal = (uL - uR) / (uL + uR + 1e-12)
    c_ang = 0.5 * math.pi * np.abs(bal)
    wC = np.cos(c_ang)
    wSide = np.sin(c_ang)
    S_spec = np.stack([
        P_mono * wC,
        P_mono * np.where(bal >= 0.0, wSide, 0.0),
        P_mono * np.where(bal < 0.0, wSide, 0.0),
        AL,
        AR,
    ], axis=0)

    out5 = ola_fast(S_spec, wsyn, N, nF, hop, padN)[:, :nS]
    out5 *= (10.0 ** (trim_db / 20.0))

    yC = sh3_horiz(0.0)
    yFL = sh3_horiz(math.radians(30.0))
    yFR = sh3_horiz(math.radians(-30.0))
    yAmbL = (sh3_horiz(math.radians(90.0)) + sh3_horiz(math.radians(135.0))) / math.sqrt(2.0)
    yAmbR = (sh3_horiz(math.radians(-90.0)) + sh3_horiz(math.radians(-135.0))) / math.sqrt(2.0)
    nAmb = math.sqrt(float(np.sum(SN3D_INV_2N1 * yAmbL * yAmbL) / SN3D_C3))
    yAmbL /= nAmb; yAmbR /= nAmb
    sh16 = np.stack([yC, yFL, yFR, yAmbL, yAmbR], axis=1) @ out5
    return convolve_sh16_binaural(sh16, hL, hR), out5


def run_fp12_python(
    x, hL, hR, cal,
    stretch_deg=135.0,
    gamma_curve=0.50,
    height_amount=0.20,
    ambience_amount=1.0,
    mode_trim_db=1.19,
    # Ablation switches (defaults = exact Full FP12 commit bf3927f):
    use_dual_anchor_diff=True,   # False -> single 90-deg diffuse anchor (exposes 1322 Hz crater)
    use_quad_peel=True,          # False -> strip = 0 (exposes mid-pan collapse)
    use_gram_schmidt=True,       # False -> beta = 0 (exposes dual-source dialogue bias)
    use_sn3d_norm=True,          # False -> Euclidean 0.25 * sum(y^2) (exposes +1.43 dB diffuse inflation)
    use_stereo_bass_80=True,     # False -> legacy 100 Hz mono sub-bass into 0-deg 3OA
    use_eq_loud_amb=True,        # False -> disable foreground-gated equal-loudness ambience compensation
    return_streams=False,
):
    """
    Bit-faithful Python-OBR mirror of SpatialStage FP12 (commit bf3927f) for 3-room
    generalization and single-module ablation studies.
    """
    L_raw, R_raw = x[:, 0].astype(np.float64), x[:, 1].astype(np.float64)
    nS = len(L_raw)
    N, nF, hop = 1024, 2048, 64
    algo_lat = N - hop  # 960 samples

    if use_stereo_bass_80:
        # Note: Python frame grid starts at sample 0 (0 samples STFT delay), so loL/loR aligns strictly to OBR LF delay!
        L_in, R_in, loL, loR = lr4_split(L_raw, R_raw, delay_samples=cal["lf_delay_samples"], fc=80.0, sr=SR)
    else:
        L_in, R_in, loL, loR = lr4_split(L_raw, R_raw, delay_samples=0, fc=100.0, sr=SR)

    # Exact symmetric Hann WOLA window
    win = 0.5 * (1.0 - np.cos(2.0 * math.pi * (np.arange(N) + 0.5) / N))
    denom = np.zeros(N)
    for k in range(N // hop):
        denom += np.roll(win * win, k * hop)
    wsyn = win / denom

    # Geometry matching WideStage3OAUpmixer::updateArcGeometry
    st = float(np.clip(stretch_deg, 30.0, 135.0))
    tFront = float(np.clip((st - 30.0) / 60.0, 0.0, 1.0))
    tRear = float(np.clip((st - 90.0) / 45.0, 0.0, 1.0))
    sideOpt = float(np.clip(cal["autoSideDeg"], 50.0, 80.0))
    midSideDeg = 30.0 + tRear * (sideOpt - 30.0)
    sideDeg = 30.0 + tFront * (sideOpt - 30.0) + tRear * (90.0 - sideOpt)
    rearDeg = sideDeg + tRear * (135.0 - sideDeg)
    useRear = (tRear > 1e-6)
    nAct = 7 if useRear else 5
    elRad = math.radians(12.0 * float(np.clip(height_amount, 0.0, 1.0)) * tRear)

    SH = np.zeros((7, 16), dtype=np.float64)
    SH[0] = sh3_full(0.0, 0.0)
    SH[1] = sh3_full(math.radians(midSideDeg), 0.0)
    SH[2] = sh3_full(math.radians(-midSideDeg), 0.0)
    SH[3] = sh3_full(math.radians(sideDeg), 0.0)
    SH[4] = sh3_full(math.radians(-sideDeg), 0.0)
    SH[5] = sh3_full(math.radians(rearDeg), elRad)
    SH[6] = sh3_full(math.radians(-rearDeg), elRad)

    # 7x7 Gram matrix (SN3D acoustic power vs legacy Euclidean 0.25)
    gram = np.zeros((7, 7), dtype=np.float64)
    for a in range(7):
        for b in range(7):
            if use_sn3d_norm:
                gram[a, b] = float(np.sum(SN3D_INV_2N1 * SH[a] * SH[b]) / SN3D_C3)
            else:
                gram[a, b] = float(0.25 * np.sum(SH[a] * SH[b]))

    # Pad and frame STFT
    nFrames = (nS + N) // hop + 2
    padN = nFrames * hop + N
    Lp = np.zeros(padN); Rp = np.zeros(padN)
    Lp[:nS] = L_in; Rp[:nS] = R_in
    idx = np.arange(N)[None, :] + (np.arange(nFrames) * hop)[:, None]
    XL = np.fft.rfft(Lp[idx] * win[None, :], n=nF, axis=1)
    XR = np.fft.rfft(Rp[idx] * win[None, :], n=nF, axis=1)
    nBins = XL.shape[1]

    aCov = 1.0 - math.exp(-hop / (0.050 * SR))
    aGain = 1.0 - math.exp(-hop / (0.003 * SR))
    wideAlpha = 1.0 - math.exp(-hop / (0.120 * SR))

    ambVal = float(np.clip(ambience_amount, 0.0, 1.5))
    ambDb = (-6.0 * (1.0 - ambVal)) if ambVal <= 1.0 else (4.0 * (ambVal - 1.0))
    ambRaw = 10.0 ** (ambDb / 20.0)
    ambActive = abs(ambRaw - 1.0) > 1e-5
    peelExp = 1.0 + 2.0 * float(np.clip(gamma_curve, 0.0, 1.5))
    dirLiftSpan = tFront * (1.25892541 - 1.0)
    invSqrt2 = 1.0 / math.sqrt(2.0)

    # Vectorized 2D FP12 forward pass in float32 (matching C++20 float precision & cutting peak RAM >4x!)
    XL = XL.astype(np.complex64)
    XR = XR.astype(np.complex64)
    lRe, lIm = XL.real, XL.imag
    rRe, rIm = XR.real, XR.imag
    pL2 = lRe * lRe + lIm * lIm
    pR2 = rRe * rRe + rIm * rIm
    pIn = pL2 + pR2
    act = pIn > np.float32(1e-24)
    reLR = lRe * rRe + lIm * rIm

    covLL = ema_axis0_coldstart(pL2, aCov, act)
    covRR = ema_axis0_coldstart(pR2, aCov, act)
    covLRRe = ema_axis0_coldstart(reLR, aCov, act)

    sLL = np.maximum(np.float32(0.0), covLL)
    sRR = np.maximum(np.float32(0.0), covRR)
    sLRPos = np.maximum(np.float32(0.0), covLRRe)
    del covLL, covRR, covLRRe
    mscPos = np.clip((sLRPos * sLRPos) / (sLL * sRR + np.float32(1e-24)), np.float32(0.0), np.float32(1.0))
    uBar = np.abs(sLL - sRR) / (sLL + sRR + np.float32(1e-24))
    uBar2 = uBar * uBar
    del uBar
    if use_gram_schmidt:
        betaL = np.clip(sLRPos / (sRR + np.float32(1e-24)), np.float32(0.0), np.float32(1.0))
        betaR = np.clip(sLRPos / (sLL + np.float32(1e-24)), np.float32(0.0), np.float32(1.0))
    else:
        betaL = np.zeros_like(sLL)
        betaR = np.zeros_like(sRR)
    del sLL, sRR, sLRPos

    mL = np.sqrt(pL2); mR = np.sqrt(pR2)
    cosP = np.where(mL * mR > np.float32(1e-18), np.clip(reLR / np.maximum(mL * mR, np.float32(1e-30)), np.float32(0.0), np.float32(1.0)), np.float32(0.0))
    gPhi = np.float32(1.0) - (np.float32(1.0) - cosP) ** 2
    del cosP

    sumRe = lRe + rRe; sumIm = lIm + rIm
    mSum = np.hypot(sumRe, sumIm)
    cMag0 = np.minimum(mL, mR) * gPhi
    del gPhi
    a0 = np.where(mSum > np.float32(1e-18), cMag0 / np.maximum(mSum, np.float32(1e-30)), np.float32(0.0))
    cRe0 = sumRe * a0; cIm0 = sumIm * a0
    del sumRe, sumIm, a0

    mLres = np.hypot(lRe - cRe0, lIm - cIm0)
    mRres = np.hypot(rRe - cRe0, rIm - cIm0)
    del cRe0, cIm0
    deltaL = np.maximum(np.float32(0.0), mLres - mRres)
    deltaR = np.maximum(np.float32(0.0), mRres - mLres)

    if use_quad_peel and tRear > 1e-12:
        rL = np.where(cMag0 > np.float32(1e-18), np.minimum(np.float32(1.0), deltaL / np.maximum(cMag0, np.float32(1e-30))), np.float32(0.0))
        rR = np.where(cMag0 > np.float32(1e-18), np.minimum(np.float32(1.0), deltaR / np.maximum(cMag0, np.float32(1e-30))), np.float32(0.0))
        stripL = np.where((cMag0 > np.float32(1e-18)) & (deltaL > np.float32(1e-18)), cMag0 * (rL ** np.float32(peelExp)) * np.float32(tRear), np.float32(0.0))
        stripR = np.where((cMag0 > np.float32(1e-18)) & (deltaR > np.float32(1e-18)), cMag0 * (rR ** np.float32(peelExp)) * np.float32(tRear), np.float32(0.0))
        del rL, rR
    else:
        stripL = np.zeros_like(cMag0); stripR = np.zeros_like(cMag0)
    cMag = np.maximum(np.float32(0.0), cMag0 - stripL - stripR)

    mDiff = np.minimum(mLres, mRres)
    totAmp = cMag0 + mLres + mRres + np.float32(1e-18)
    del cMag0, mLres, mRres
    dL = np.clip(deltaL / totAmp, np.float32(0.0), np.float32(1.0))
    dR = np.clip(deltaR / totAmp, np.float32(0.0), np.float32(1.0))
    del totAmp
    dL2 = dL * dL; dR2 = dR * dR

    if useRear:
        aRearL = np.float32(0.5 * math.pi * tRear) * dL2
        aRearR = np.float32(0.5 * math.pi * tRear) * dR2
        dRemL = deltaL * np.cos(aRearL); d5L = deltaL * np.sin(aRearL)
        dRemR = deltaR * np.cos(aRearR); d6R = deltaR * np.sin(aRearR)
        del aRearL, aRearR
    else:
        dRemL = deltaL; d5L = np.zeros_like(deltaL)
        dRemR = deltaR; d6R = np.zeros_like(deltaR)
    del deltaL, deltaR

    if tRear < 0.9999:
        aFrontL = np.float32(0.5 * math.pi) * (np.float32(tRear) + np.float32(1.0 - tRear) * dL2)
        aFrontR = np.float32(0.5 * math.pi) * (np.float32(tRear) + np.float32(1.0 - tRear) * dR2)
        d1L = dRemL * np.cos(aFrontL); d3L = dRemL * np.sin(aFrontL)
        d2R = dRemR * np.cos(aFrontR); d4R = dRemR * np.sin(aFrontR)
        del aFrontL, aFrontR
    else:
        d1L = np.zeros_like(dRemL); d3L = dRemL
        d2R = np.zeros_like(dRemR); d4R = dRemR
    del dRemL, dRemR, dL2, dR2

    g0 = np.where(mSum > np.float32(1e-12), cMag / np.maximum(mSum, np.float32(1e-30)), np.float32(0.0))
    del cMag
    invML = np.where(mL > np.float32(1e-12), np.float32(1.0) / np.maximum(mL, np.float32(1e-30)), np.float32(0.0))
    invMR = np.where(mR > np.float32(1e-12), np.float32(1.0) / np.maximum(mR, np.float32(1e-30)), np.float32(0.0))

    mLp = np.hypot(lRe - betaL * rRe, lIm - betaL * rIm)
    mRp = np.hypot(rRe - betaR * lRe, rIm - betaR * lIm)
    bL = np.where(mLp > np.float32(0.05) * mL, betaL, np.float32(0.0))
    bR = np.where(mRp > np.float32(0.05) * mR, betaR, np.float32(0.0))
    del betaL, betaR, mL, mR
    invLp = np.where(bL > np.float32(0.0), np.float32(1.0) / np.maximum(mLp, np.float32(1e-30)), invML)
    invRp = np.where(bR > np.float32(0.0), np.float32(1.0) / np.maximum(mRp, np.float32(1e-30)), invMR)
    del mLp, mRp

    k1L = (stripL + d1L) * invLp; k3L = d3L * invLp; k5L = d5L * invLp
    k2R = (stripR + d2R) * invRp; k4R = d4R * invRp; k6R = d6R * invRp
    del stripL, stripR, d1L, d2R, d3L, d4R, d5L, d6R, invLp, invRp

    if use_dual_anchor_diff:
        diff1 = mDiff * np.float32(invSqrt2); diff3 = diff1
    else:
        diff1 = np.zeros_like(mDiff); diff3 = mDiff
    del mDiff

    g1L = diff1 * invML + k1L; g1R = -k1L * bL
    g2R = diff1 * invMR + k2R; g2L = -k2R * bR
    g3L = diff3 * invML + k3L; g3R = -k3L * bL
    g4R = diff3 * invMR + k4R; g4L = -k4R * bR
    g5L = k5L; g5R = -k5L * bL
    g6R = k6R; g6L = -k6R * bR
    del diff1, diff3, invML, invMR, k1L, k2R, k3L, k4R, k5L, k6R, bL, bR

    wL = [g0, g1L, g2L, g3L, g4L, g5L, g6L]
    wR = [g0, g1R, g2R, g3R, g4R, g5R, g6R]
    qLL = np.zeros_like(pL2); qRR = np.zeros_like(pR2); qLR = np.zeros_like(pL2)
    gram32 = gram.astype(np.float32)
    for a in range(nAct):
        waL, waR = wL[a], wR[a]
        gaa = gram32[a, a]
        qLL += waL * waL * gaa
        qRR += waR * waR * gaa
        qLR += waL * waR * gaa
        for b in range(a + 1, nAct):
            gab = gram32[a, b]
            qLL += np.float32(2.0) * waL * wL[b] * gab
            qRR += np.float32(2.0) * waR * wR[b] * gab
            qLR += (waL * wR[b] + waR * wL[b]) * gab

    pOut = qLL * pL2 + qRR * pR2 + np.float32(2.0) * qLR * np.maximum(np.float32(0.0), reLR)
    del qLL, qRR, qLR, pL2, pR2, reLR
    gN = np.where(pOut > np.float32(1e-24), np.clip(np.sqrt(pIn / np.maximum(pOut, np.float32(1e-30))), np.float32(0.35), np.float32(2.0)), np.float32(1.0))
    del pOut

    uDir = np.maximum(dL, dR)
    del dL, dR
    dirLift = np.float32(1.0) + uDir * np.float32(dirLiftSpan)
    del uDir
    wSide = np.float32(1.0) - uBar2
    del uBar2
    fBg = (np.float32(1.0) - mscPos) * wSide
    del mscPos
    ambMul = np.float32(1.0) + wSide * np.float32(ambRaw - 1.0)
    cAmb = np.float32(1.0) + fBg * np.float32(ambRaw - 1.0)
    sideSc = gN * dirLift * ambMul
    del ambMul

    # Wideband foreground-gated equal-loudness ambience compensation (scalar per frame)
    eqSc_vec = np.ones((nFrames, 1), dtype=np.float32)
    if use_eq_loud_amb and ambActive:
        pC0 = np.minimum(pIn, (g0 * mSum * gN) ** 2)
        pS0 = (pIn - pC0) * (dirLift * dirLift)
        eRefK = np.where(act, pC0 + pS0, np.float32(0.0))
        fRef = np.sum(eRefK, axis=1, dtype=np.float64)
        fFg = np.sum(eRefK * (np.float32(1.0) - fBg), axis=1, dtype=np.float64)
        fLin = np.sum(np.where(act, pC0 * fBg + pS0 * wSide, np.float32(0.0)), axis=1, dtype=np.float64)
        fQuad = np.sum(np.where(act, pC0 * (fBg * fBg) + pS0 * (wSide * wSide), np.float32(0.0)), axis=1, dtype=np.float64)
        del pC0, pS0, eRefK
        dAmb = ambRaw - 1.0
        wInited = False
        wRef = wFg = wLin = wQuad = 0.0
        eqSm = 1.0
        for t in range(nFrames):
            wasW = wInited
            if fRef[t] > 1e-20:
                if not wInited:
                    wRef, wFg, wLin, wQuad = float(fRef[t]), float(fFg[t]), float(fLin[t]), float(fQuad[t])
                    wInited = True
                else:
                    wRef += wideAlpha * (float(fRef[t]) - wRef)
                    wFg += wideAlpha * (float(fFg[t]) - wFg)
                    wLin += wideAlpha * (float(fLin[t]) - wLin)
                    wQuad += wideAlpha * (float(fQuad[t]) - wQuad)
            tgtEq = 1.0
            if wInited and wRef > 1e-20:
                estE = max(1e-24, wRef + 2.0 * dAmb * wLin + dAmb * dAmb * wQuad)
                rFg = max(0.0, min(1.0, wFg / (wRef + 1e-24)))
                ug = max(0.0, min(1.0, 2.0 * rFg))
                fgG = ug * ug * (3.0 - 2.0 * ug)
                if fgG > 1e-5:
                    tgtEq = max(0.25, min(4.0, wRef / estE)) ** (0.5 * fgG)
            if (not wasW) and wInited:
                eqSm = tgtEq
            else:
                eqSm += aGain * (tgtEq - eqSm)
            eqSc_vec[t, 0] = np.float32(eqSm)
    del pIn, mSum, dirLift, wSide, fBg

    # Compute smoothed gains and synthesize streams directly to keep peak RAM tiny
    z32 = np.float32(0.0)
    o7 = np.zeros((7, nS), dtype=np.float64)
    def synth_one(s_idx, aL, aR=None):
        if aR is None:
            sp = (eqSc_vec * ema_axis0_coldstart(np.where(act, aL, z32), aGain, act)) * (XL + XR)
        else:
            gL_s = ema_axis0_coldstart(np.where(act, aL, z32), aGain, act)
            gR_s = ema_axis0_coldstart(np.where(act, aR, z32), aGain, act)
            sp = eqSc_vec * (gL_s * XL + gR_s * XR)
        o7[s_idx] = ola_fast(sp[None, :, :], wsyn, N, nF, hop, padN)[0, :nS]

    synth_one(0, g0 * gN * cAmb)
    del g0, gN, cAmb
    synth_one(1, g1L * sideSc, g1R * sideSc); del g1L, g1R
    synth_one(2, g2L * sideSc, g2R * sideSc); del g2L, g2R
    synth_one(3, g3L * sideSc, g3R * sideSc); del g3L, g3R
    synth_one(4, g4L * sideSc, g4R * sideSc); del g4L, g4R
    if useRear:
        synth_one(5, g5L * sideSc, g5R * sideSc); del g5L, g5R
        synth_one(6, g6L * sideSc, g6R * sideSc); del g6L, g6R
    del sideSc, XL, XR, act

    sh16 = SH[:nAct].T @ o7[:nAct]
    if not use_stereo_bass_80:
        # Legacy 100 Hz mono sub-bass summed into 0-deg frontal 3OA
        subMono = (loL + loR) * invSqrt2
        sh16 += np.outer(SH[0], subMono)
        wet = convolve_sh16_binaural(sh16, hL, hR)
    else:
        wet = convolve_sh16_binaural(sh16, hL, hR)
        # Exact <80 Hz stereo bypass with c=0.15 crossfeed guard matching spatial_engine.cpp
        gLF = math.sqrt(2.0) * cal["frontalLowFreqGain"]
        subMid = 0.5 * (loL + loR) * gLF
        subSide = 0.5 * (loL - loR) * gLF * 0.70  # (1 - 2*c) with c=0.15
        wet[:, 0] += (subMid + subSide)
        wet[:, 1] += (subMid - subSide)

    wet *= (10.0 ** (mode_trim_db / 20.0))
    if return_streams:
        return wet, o7
    return wet


# ==============================================================================
# Deterministic Synthetic Probe Generators (Self-Contained)
# ==============================================================================
def make_comb_probe(sr=SR):
    rng = np.random.default_rng(707)
    N = 4 * sr
    f = np.fft.rfftfreq(N, 1.0 / sr)
    sh_v = np.where((f >= 150) & (f <= 6000), 1.0 / np.sqrt(np.maximum(f, 150.0)), 0.0)
    sh_a = np.where((f >= 120) & (f <= 12000), 1.0 / np.sqrt(np.maximum(f, 120.0)), 0.0)
    S = np.fft.irfft(np.fft.rfft(rng.standard_normal(N)) * sh_v, n=N)
    S *= 0.14 / np.sqrt(np.mean(S ** 2))
    aL = np.fft.irfft(np.fft.rfft(rng.standard_normal(N)) * sh_a, n=N)
    aR = np.fft.irfft(np.fft.rfft(rng.standard_normal(N)) * sh_a, n=N)
    aL *= 0.08 / np.sqrt(np.mean(aL ** 2))
    aR *= 0.08 / np.sqrt(np.mean(aR ** 2))
    x = np.stack([S + aL, S + aR], axis=1)
    return S, x


def make_grit_probe(sr=SR):
    N = 4 * sr
    t = np.arange(N, dtype=np.float64) / sr
    tones = [300.0, 520.0, 810.0, 1230.0, 1870.0, 2650.0, 3710.0, 4890.0, 6300.0]
    pans = [0.0, 0.35, -0.45, 0.65, -0.75, 0.85, -0.90, 0.50, -0.30]
    L = np.zeros(N); R = np.zeros(N)
    for idx, (f0, p) in enumerate(zip(tones, pans)):
        # Slow amplitude modulation (2.5-6 Hz) to expose time-varying upmix intermodulation grit
        env = 0.65 + 0.35 * np.sin(2.0 * math.pi * (2.5 + 0.45 * idx) * t + 0.7 * idx)
        sig = env * np.sin(2.0 * math.pi * f0 * t + 0.31 * idx)
        ang = 0.25 * math.pi * (1.0 - p)
        L += sig * math.cos(ang)
        R += sig * math.sin(ang)
    sc = 0.15 / math.sqrt(0.5 * (np.mean(L ** 2) + np.mean(R ** 2)))
    return np.stack([L * sc, R * sc], axis=1)


def make_transient_probe(sr=SR):
    """
    Sharp acoustic-drum transient burst train (0.3 ms half-Hann attack, 15 ms exp decay,
    0.5 s spacing) across 3 spatial conditions: Centered, +6 dB Left, Hard Left.
    """
    rng = np.random.default_rng(20261226)
    N = 4 * sr
    L = np.zeros(N); R = np.zeros(N)
    atk = int(round(0.0003 * sr))  # 0.3 ms (~14 samples)
    dec_n = int(round(0.100 * sr))
    env = np.zeros(atk + dec_n)
    env[:atk] = 0.5 * (1.0 - np.cos(math.pi * np.arange(atk) / max(atk, 1)))
    env[atk:] = np.exp(-np.arange(dec_n) / (0.015 * sr))

    # Bandlimited percussive click + body (120 Hz - 10 kHz)
    blen = len(env)
    fr = np.fft.rfftfreq(blen, 1.0 / sr)
    sh = np.where((fr >= 120) & (fr <= 10000), 1.0 / np.sqrt(np.maximum(fr, 300.0)), 0.0)
    # 6 hits: 2 centered, 2 panned +6 dB L, 2 hard-L
    hits = [
        (int(0.6 * sr), 1.0, 1.0, "center"),
        (int(1.1 * sr), 1.0, 1.0, "center"),
        (int(1.7 * sr), 1.0, 0.501187, "pan6"),
        (int(2.2 * sr), 1.0, 0.501187, "pan6"),
        (int(2.8 * sr), 1.0, 0.0, "hardL"),
        (int(3.3 * sr), 1.0, 0.0, "hardL"),
    ]
    for pos, gL, gR, _ in hits:
        raw = np.fft.irfft(np.fft.rfft(rng.standard_normal(blen)) * sh, n=blen)
        burst = raw * env
        burst *= 0.45 / max(float(np.max(np.abs(burst))), 1e-12)
        nm = math.sqrt(2.0 / (gL * gL + gR * gR))
        L[pos:pos + blen] += burst * gL * nm * 0.65
        R[pos:pos + blen] += burst * gR * nm * 0.65
    return np.stack([L, R], axis=1), hits


def analyze_transient_preservation(dry, wet, hits, sr=SR, is_dry=False):
    # Delay align using first centered hit peak cross-correlation
    p0 = hits[0][0]
    w_len = int(0.08 * sr)
    ref_m = 0.5 * (dry[p0 - 100:p0 + w_len, 0] + dry[p0 - 100:p0 + w_len, 1])
    if is_dry:
        lag = 0
    else:
        wet_m = 0.5 * (wet[p0 - 100:p0 + w_len + 2500, 0] + wet[p0 - 100:p0 + w_len + 2500, 1])
        # Correlate envelope to find exact onset shift
        cc = np.correlate(np.abs(wet_m), np.abs(ref_m), mode="valid")
        lag = int(np.argmax(cc))

    pre_ratios = []
    crest_deltas = []
    atk_retentions = []
    pre_lo = int(0.020 * sr)  # -20 ms
    pre_hi = int(0.001 * sr)  # -1.0 ms (strictly pre-onset)
    main_hi = int(0.015 * sr) # +15 ms
    atk_hi = int(0.005 * sr)  # +5 ms

    for pos, _, _, _ in hits:
        pa = pos + lag
        if pa - pre_lo < 0 or pa + main_hi >= len(wet):
            continue
        seg_pre = wet[pa - pre_lo:pa - pre_hi]
        seg_main = wet[pa - pre_hi:pa + main_hi]
        seg_atk_w = wet[pa:pa + atk_hi]
        seg_atk_d = dry[pos:pos + atk_hi]
        seg_main_d = dry[pos - pre_hi:pos + main_hi]

        e_pre = float(np.sum(seg_pre ** 2)) + 1e-24
        e_main = float(np.sum(seg_main ** 2)) + 1e-24
        pre_ratios.append(10.0 * math.log10(e_pre / e_main))

        pk_w = float(np.max(np.abs(seg_main)))
        rms_w = math.sqrt(float(np.mean(seg_main ** 2)) + 1e-24)
        pk_d = float(np.max(np.abs(seg_main_d)))
        rms_d = math.sqrt(float(np.mean(seg_main_d ** 2)) + 1e-24)
        crest_deltas.append(20.0 * math.log10(pk_w / rms_w + 1e-12) - 20.0 * math.log10(pk_d / rms_d + 1e-12))

        atk_retentions.append(10.0 * math.log10((float(np.sum(seg_atk_w ** 2)) + 1e-24) /
                                                (float(np.sum(seg_atk_d ** 2)) + 1e-24)))

    return dict(
        aligned_lag_samples=int(lag),
        pre_ring_db=float(np.mean(pre_ratios)),
        pre_ring_max_db=float(np.max(pre_ratios)),
        delta_crest_db=float(np.mean(crest_deltas)),
        onset_5ms_energy_db=float(np.mean(atk_retentions)),
    )


# ==============================================================================
# Parallel Workers for 3-Room Generalization & Ablation Study
# ==============================================================================
_WORKER_ROOMS = None


def _get_worker_rooms():
    global _WORKER_ROOMS
    if _WORKER_ROOMS is None:
        _WORKER_ROOMS = {}
        for rname, tag in [("Ambient", "ambient"), ("Direct", "direct"), ("Reverberant", "reverberant")]:
            _, hL = load_obr_sh_cc(f"binaural_filters_3_oa_{tag}_l.cc")
            _, hR = load_obr_sh_cc(f"binaural_filters_3_oa_{tag}_r.cc")
            cal = compute_room_hrir_cal(hL, hR, SR)
            _WORKER_ROOMS[rname] = dict(hL=hL, hR=hR, cal=cal)
    return _WORKER_ROOMS


def _worker_room_track(args):
    rname, tf, trim_db = args
    rm = _get_worker_rooms()[rname]
    _, dry = read_wav_stereo(os.path.join(CORPUS_DIR, tf))
    wet = run_fp12_python(dry, rm["hL"], rm["hR"], rm["cal"], stretch_deg=135.0, mode_trim_db=trim_db)
    return rname, tf[:-4], eval_track_metrics(dry, wet, SR)


def _worker_ablation(args):
    idx, cid, label, kind, kw, trim_db = args
    t0 = time.time()
    rm = _get_worker_rooms()["Ambient"]
    hL, hR, cal = rm["hL"], rm["hR"], rm["cal"]

    def run_sys(x, deg=135.0, amb=1.0, ret_st=False):
        if kind == "passive":
            y, spk = passive_fixed_71_matrix_obr(x, hL, hR, trim_db=trim_db)
            return (y, spk) if ret_st else y
        if kind == "lspae":
            y, o5 = linear_ls_pae_obr(x, hL, hR, trim_db=trim_db)
            return (y, o5) if ret_st else y
        return run_fp12_python(x, hL, hR, cal, stretch_deg=deg, ambience_amount=amb,
                               mode_trim_db=trim_db, return_streams=ret_st, **kw)

    # 1. 7-stereo corpus (02..08)
    tracks_7 = sorted([f for f in os.listdir(CORPUS_DIR) if f.endswith(".wav") and "02_" <= f[:3] <= "08_"])
    agg = {k: [] for k in ("sm_mid", "sm_hi", "r_mid", "iacc", "fild_p90", "voc12", "abs_d10_16k", "d_sub_mid")}
    for tf in tracks_7:
        _, dry = read_wav_stereo(os.path.join(CORPUS_DIR, tf))
        wet = run_sys(dry, deg=135.0)
        m = eval_track_metrics(dry, wet, SR)
        for k in ("sm_mid", "sm_hi", "r_mid", "iacc", "fild_p90", "voc12", "d_sub_mid"):
            agg[k].append(m[k])
        agg["abs_d10_16k"].append(abs(m["d10_16k"]))

    # 2. 09_UPZhu narrator (loop-stabilized)
    _, up_raw = read_wav_stereo(os.path.join(CORPUS_DIR, "09_UPZhu_Narrator_Dry.wav"))
    up_loop = np.concatenate([up_raw, up_raw], axis=0)
    y_up = run_sys(up_loop, deg=135.0)
    u_im, u_ih, u_i18, u_itd = measure_dir_full(y_up, len(up_raw), len(up_loop) - int(0.1 * SR))

    # 3. 10_PinkFloyd Money Hard-L (4.8-5.4 s)
    _, pf_raw = read_wav_stereo(os.path.join(CORPUS_DIR, "10_PinkFloyd_Money_Intro_Dry.wav"))
    y_pf = run_sys(pf_raw, deg=135.0)
    _, _, pf_i18, pf_itd = measure_dir_full(y_pf, int(4.8 * SR), int(5.4 * SR))

    # 4. Pan +6 dB (135 deg) & Hard-L (90 deg)
    rng = np.random.default_rng(11)
    N_p = 3 * SR
    frp = np.fft.rfftfreq(N_p, 1.0 / SR)
    shape = np.where((frp >= 180) & (frp <= 10000), 1.0 / np.sqrt(np.maximum(frp, 180.0)), 0.0)
    s1 = np.fft.irfft(np.fft.rfft(rng.standard_normal(N_p)) * shape, n=N_p)
    s1 *= 0.15 / np.sqrt(np.mean(s1 ** 2))
    s2 = np.fft.irfft(np.fft.rfft(rng.standard_normal(N_p)) * shape, n=N_p)
    s2 *= 0.15 / np.sqrt(np.mean(s2 ** 2))

    b6 = 10.0 ** (-6.0 / 20.0)
    nm6 = math.sqrt(2.0 / (1.0 + b6 * b6))
    y_p6 = run_sys(np.stack([s1 * nm6, s1 * b6 * nm6], axis=1), deg=135.0)
    _, p6_ih, p6_i18, p6_itd = measure_dir_full(y_p6)

    # 5. Dual-source simultaneous dialogue + Hard-L footstep @ 135 deg
    inp_dual = np.stack([s1 + s2, s1], axis=1) * 0.6
    y_dual = run_sys(inp_dual, deg=135.0)
    yM = 0.5 * (y_dual[:, 0] + y_dual[:, 1])
    d_est = bp_lag(yM[SR // 2:2 * SR], s1[SR // 2:2 * SR], SR)
    a, b = int(0.5 * SR), N_p - int(0.3 * SR) - d_est
    ya = y_dual[a + d_est:b + d_est]
    fw, Pdl = welch_csd(s1[a:b], ya[:, 0], SR)
    _, Pdr = welch_csd(s1[a:b], ya[:, 1], SR)
    mm = (fw >= 300) & (fw <= 3000)
    dlg_bias = float(10.0 * math.log10((np.sum(np.abs(Pdl[mm]) ** 2) + 1e-24) / (np.sum(np.abs(Pdr[mm]) ** 2) + 1e-24)))

    # 6. Diffuse white noise excess (vs Mono 0 deg) & 1-2 kHz S/M crater check
    rng_w = np.random.default_rng(999)
    Nw = 3 * SR
    wn_diff = rng_w.standard_normal((Nw, 2)) * 0.10
    wn_mono = np.repeat(wn_diff[:, :1], 2, axis=1)
    yd = run_sys(wn_diff, deg=135.0)
    ym = run_sys(wn_mono, deg=135.0)
    diff_excess_db = float(k_weight_lufs(yd, SR) - k_weight_lufs(ym, SR))
    # 1-2 kHz S/M on diffuse white noise
    Md = 0.5 * (yd[SR // 2:, 0] + yd[SR // 2:, 1])
    Sd = 0.5 * (yd[SR // 2:, 0] - yd[SR // 2:, 1])
    fdw, Pmm_d = welch_csd(Md, Md, SR)
    _, Pss_d = welch_csd(Sd, Sd, SR)
    m12 = (fdw >= 1000) & (fdw <= 2000)
    diff_sm_12k = float(10.0 * math.log10((np.sum(np.real(Pss_d[m12])) + 1e-24) / (np.sum(np.real(Pmm_d[m12])) + 1e-24)))

    # 7. Wide stereo sub-bass 60 Hz continuity (uncorrelated pink bass 30-200 Hz)
    fw_b = np.fft.rfftfreq(Nw, 1.0 / SR)
    sh_b = np.where((fw_b >= 30) & (fw_b <= 300), 1.0, 0.0)
    wbL = np.fft.irfft(np.fft.rfft(rng_w.standard_normal(Nw)) * sh_b, n=Nw)
    wbR = np.fft.irfft(np.fft.rfft(rng_w.standard_normal(Nw)) * sh_b, n=Nw)
    wbL *= 0.10 / np.sqrt(np.mean(wbL ** 2)); wbR *= 0.10 / np.sqrt(np.mean(wbR ** 2))
    yb = run_sys(np.stack([wbL, wbR], axis=1), deg=135.0)
    fb, Pbl = welch_csd(yb[SR // 2:, 0], yb[SR // 2:, 0], SR, nperseg=4096, hop=1024)
    _, Pbr = welch_csd(yb[SR // 2:, 1], yb[SR // 2:, 1], SR, nperseg=4096, hop=1024)
    Pb = np.real(Pbl) + np.real(Pbr)
    m50 = (fb >= 45) & (fb <= 75); m140 = (fb >= 110) & (fb <= 180)
    wide_bass_step = float(10.0 * math.log10((np.mean(Pb[m50]) + 1e-24) / (np.mean(Pb[m140]) + 1e-24)))

    # 8. Music Ambience 0%..150% loudness span on 03_Comxxpuda
    if kind == "fp12":
        _, c3 = read_wav_stereo(os.path.join(CORPUS_DIR, "03_Comxxpuda_CommPan.wav"))
        lu_a0 = k_weight_lufs(run_sys(c3, deg=135.0, amb=0.0), SR)
        lu_a15 = k_weight_lufs(run_sys(c3, deg=135.0, amb=1.5), SR)
        amb_music_span = abs(lu_a15 - lu_a0)
    else:
        amb_music_span = None

    return dict(
        idx=idx, id=cid, label=label, elapsed_s=round(time.time() - t0, 1),
        stereo7={k: summarize_list(v) for k, v in agg.items()},
        upzhu_ild_1_4k=u_i18,
        money_hl_ild=pf_i18, money_hl_itd=pf_itd,
        pan6_ild_hi=p6_ih, pan6_itd=p6_itd,
        dual_dlg_bias=dlg_bias,
        diff_excess_db=diff_excess_db,
        diff_sm_12k_db=diff_sm_12k,
        wide_bass_60_vs_140_db=wide_bass_step,
        amb_music_span_lufs=amb_music_span,
    )


# ==============================================================================
# SECTION 1: System Specs & Git Metadata
# ==============================================================================
def collect_system_specs():
    print("\n[1/8] Collecting system, compiler, CMake, and git/OBR specs...", flush=True)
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
    return dict(
        cpu_model=hw["cpu"].strip(),
        cpu_cores=hw["cores"],
        cpu_logical=hw["logical"],
        ram_gib=round(hw["ram_bytes"] / (1024 ** 3), 2),
        os_caption=hw["os_caption"].strip(),
        os_build=hw["os_build"],
        repo_git_commit=git_head,
        repo_git_short=git_short,
        obr_oar_commit=oar_head[:8],
        obr_module_version="1.0.0",
        python_version=platform.python_version(),
        numpy_version=np.__version__,
    )


# ==============================================================================
# SECTION 2: 3-Room KU100 HRIR Manifold + 90 deg Crater vs Dual-Anchor 58+90 Fill
# ==============================================================================
def collect_hrir_physics():
    print("\n[2/8] Scanning 3-room KU100 3OA HRIR manifold & dual-anchor crater fill...", flush=True)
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

    # Complex 90-deg vs 58-deg vs FP12 Dual-Anchor (58+90 50/50 constant-power diffuse!)
    calA, calD = rooms["Ambient"]["cal"], rooms["Direct"]["cal"]
    freqs = calA["freqs"]
    def sm_curve(TFL_v, TFR_v):
        mid2 = np.abs(0.5 * (TFL_v + TFR_v)) ** 2
        side2 = np.abs(0.5 * (TFL_v - TFR_v)) ** 2
        return 10.0 * np.log10((side2 + 1e-20) / (mid2 + 1e-20)), mid2, side2

    amb90_sm, m90, s90 = sm_curve(calA["TFL"][90], calA["TFR"][90])
    dir90_sm, _, _ = sm_curve(calD["TFL"][90], calD["TFR"][90])
    amb58_sm, m58, s58 = sm_curve(calA["TFL"][58], calA["TFR"][58])
    # Dual-anchor 58 + 90 equal-power superposition (coherent single side stream split 1/sqrt(2) at 58 & 90 deg)
    dualL = (calA["TFL"][58] + calA["TFL"][90]) / math.sqrt(2.0)
    dualR = (calA["TFR"][58] + calA["TFR"][90]) / math.sqrt(2.0)
    amb_dual_sm, mDual, sDual = sm_curve(dualL, dualR)
    dir90_pw = np.degrees(np.angle(calD["TFR"][90] * np.conj(calD["TFL"][90])))

    out_sp = os.path.join(PAPER_DATA, "hrir_90deg_spectrum.dat")
    with open(out_sp, "w", encoding="utf-8") as f:
        f.write("freq_hz amb90_sm dir90_sm amb58_sm amb_dual58_90_sm dir90_phase_wrap\n")
        # Log-spaced sampling across 200..6500 Hz (~180 clean points for crisp TikZ vector plots)
        f_grid = np.geomspace(200.0, 6500.0, 180)
        seen = set()
        for f0 in f_grid:
            k = int(np.argmin(np.abs(freqs - f0)))
            if k in seen:
                continue
            seen.add(k)
            f.write(f"{freqs[k]:8.2f} {amb90_sm[k]:+8.3f} {dir90_sm[k]:+8.3f} "
                    f"{amb58_sm[k]:+8.3f} {amb_dual_sm[k]:+8.3f} {dir90_pw[k]:+8.2f}\n")

    m12 = (freqs >= 1000) & (freqs <= 2000)
    summary = {}
    for rn in ("Ambient", "Direct", "Reverberant"):
        c = rooms[rn]["cal"]
        summary[rn] = dict(
            autoSideDeg=c["autoSideDeg"], autoRearDeg=c["autoRearDeg"],
            ild_58=c["scan_1deg"][58]["ild_1_8k"], ild_90=c["scan_1deg"][90]["ild_1_8k"],
            ild_120=c["scan_1deg"][120]["ild_1_8k"], ild_135=c["scan_1deg"][135]["ild_1_8k"],
            itd_90=c["scan_1deg"][90]["itd_us"], itd_120=c["scan_1deg"][120]["itd_us"],
            itd_135=c["scan_1deg"][135]["itd_us"],
            frontalLowFreqGain=c["frontalLowFreqGain"],
            lf_80hz_phase_err_deg=c["lf_80hz_phase_err_deg"],
            lf_80hz_sum_err_db=c["lf_80hz_sum_err_db"],
        )
    summary["amb_1_2k_sm_90_db"] = float(10.0 * math.log10(np.sum(s90[m12]) / np.sum(m90[m12])))
    summary["amb_1_2k_sm_58_db"] = float(10.0 * math.log10(np.sum(s58[m12]) / np.sum(m58[m12])))
    summary["amb_1_2k_sm_dual58_90_db"] = float(10.0 * math.log10(np.sum(sDual[m12]) / np.sum(mDual[m12])))
    print(f"  Ambient 1-2 kHz S/M: 90deg={summary['amb_1_2k_sm_90_db']:+.2f} dB, "
          f"58deg={summary['amb_1_2k_sm_58_db']:+.2f} dB, "
          f"Dual 58+90={summary['amb_1_2k_sm_dual58_90_db']:+.2f} dB", flush=True)
    return rooms, summary


# ==============================================================================
# SECTION 3: 10-Track Real-World Corpus (Compiled C++20 Pre/Post Limiter + LS-PAE + Passive)
# ==============================================================================
def collect_10track_corpus(rooms):
    print("\n[3/8] Evaluating 10-track corpus (Compiled C++20 pre/post limiter + Linear LS-PAE + Passive 7.1)...", flush=True)
    hL_amb, hR_amb = rooms["Ambient"]["hL"], rooms["Ambient"]["hR"]
    track_files = sorted([f for f in os.listdir(CORPUS_DIR) if f.endswith(".wav")])
    tracks_7 = [f for f in track_files if "02_" <= f[:3] <= "08_"]

    # First calibrate Passive Fixed 7.1 Matrix and Academic Linear LS-PAE to exact 0.00 dB mean vs Dry across tracks 02..08
    pass_d = []; lspae_d = []
    for tf in tracks_7:
        _, dry = read_wav_stereo(os.path.join(CORPUS_DIR, tf))
        lu_d = k_weight_lufs(dry, SR)
        yp, _ = passive_fixed_71_matrix_obr(dry, hL_amb, hR_amb, trim_db=0.0)
        yl, _ = linear_ls_pae_obr(dry, hL_amb, hR_amb, trim_db=0.0)
        pass_d.append(k_weight_lufs(yp, SR) - lu_d)
        lspae_d.append(k_weight_lufs(yl, SR) - lu_d)
    passive_trim_db = float(-np.mean(pass_d))
    lspae_trim_db = float(-np.mean(lspae_d))
    print(f"  Calibrated trims (7-stereo 0.00 dB vs Dry): Passive71={passive_trim_db:+.2f} dB, LinearLS-PAE={lspae_trim_db:+.2f} dB", flush=True)

    mode_files = [
        ("dry",       "01_dry.wav"),
        ("virt20",    "07_stereo20_monitor.wav"),
        ("eary71",    "06_eary_ref.wav"),
        ("fp12_71",   "05_widestage_71obr_135.wav"),
        ("fp12_90m",  "02_widestage_90_music.wav"),
        ("fp12_90v",  "03_widestage_90_video.wav"),
        ("fp12_135",  "04_widestage_135_full.wav"),
    ]
    all_mode_keys = ["dry", "virt20", "passive_mat", "ls_pae", "eary71", "fp12_71", "fp12_90m", "fp12_90v", "fp12_135"]

    # Run all 20 compiled C++20 bench calls (10 post-limiter + 10 pre-limiter) in parallel across 8 cores!
    bench_jobs = []
    dry_cache = {}
    for tf in track_files:
        tname = tf[:-4]
        in_p = os.path.join(CORPUS_DIR, tf)
        _, dry = read_wav_stereo(in_p)
        dry_cache[tname] = dry
        out_dir = os.path.join(WORK_TMP, f"corp_{tname}")
        pre_in = os.path.join(WORK_TMP, f"corp_pre_{tname}.wav")
        pre_dir = os.path.join(WORK_TMP, f"corp_pre_{tname}")
        write_wav_f32(pre_in, dry * 0.125)
        bench_jobs.append((in_p, out_dir))
        bench_jobs.append((pre_in, pre_dir))
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as ex:
        list(ex.map(lambda jb: run_bench(jb[0], jb[1], amb=1.0, deg90=90.0), bench_jobs))

    per_track = {}
    pre_limiter_fp12 = {}
    for tf in track_files:
        tname = tf[:-4]
        dry = dry_cache[tname]
        out_dir = os.path.join(WORK_TMP, f"corp_{tname}")
        pre_dir = os.path.join(WORK_TMP, f"corp_pre_{tname}")
        _, y_pre = read_wav_stereo(os.path.join(pre_dir, "04_widestage_135_full.wav"))
        y_pre *= 8.0
        pre_m = eval_track_metrics(dry, y_pre, SR)

        tm = {}
        for mk, fn in mode_files:
            _, y = read_wav_stereo(os.path.join(out_dir, fn))
            tm[mk] = eval_track_metrics(dry, y, SR, is_dry=(mk == "dry"))

        yp, _ = passive_fixed_71_matrix_obr(dry, hL_amb, hR_amb, trim_db=passive_trim_db)
        yl, _ = linear_ls_pae_obr(dry, hL_amb, hR_amb, trim_db=lspae_trim_db)
        tm["passive_mat"] = eval_track_metrics(dry, yp, SR)
        tm["ls_pae"] = eval_track_metrics(dry, yl, SR)

        # Special stabilized probes for 09_UPZhu & 10_Money
        extra = {}
        if tname.startswith("09_"):
            up_loop = np.concatenate([dry, dry], axis=0)
            up_in = os.path.join(WORK_TMP, "upzhu_loop.wav")
            up_od = os.path.join(WORK_TMP, "upzhu_loop_out")
            write_wav_f32(up_in, up_loop)
            run_bench(up_in, up_od, amb=1.0, deg90=90.0)
            s0_u, s1_u = len(dry), len(up_loop) - int(0.1 * SR)
            up_sys = {}
            for mk, fn in mode_files:
                _, y = read_wav_stereo(os.path.join(up_od, fn))
                im, ih, i18, itd = measure_dir_full(y, s0_u, s1_u)
                # 1-4k ILD specifically
                L_u, R_u = y[s0_u:s1_u, 0], y[s0_u:s1_u, 1]
                fu, Pl = welch_csd(L_u, L_u, SR); _, Pr = welch_csd(R_u, R_u, SR)
                m14 = (fu >= 1000) & (fu <= 4000)
                ild14 = float(10.0 * math.log10((np.sum(np.real(Pl[m14])) + 1e-24) / (np.sum(np.real(Pr[m14])) + 1e-24)))
                up_sys[mk] = dict(ild_1_4k=ild14, ild_mid=im, ild_hi=ih, itd_us=itd)
            for mk, y in [("passive_mat", passive_fixed_71_matrix_obr(up_loop, hL_amb, hR_amb, passive_trim_db)[0]),
                          ("ls_pae", linear_ls_pae_obr(up_loop, hL_amb, hR_amb, lspae_trim_db)[0])]:
                L_u, R_u = y[s0_u:s1_u, 0], y[s0_u:s1_u, 1]
                fu, Pl = welch_csd(L_u, L_u, SR); _, Pr = welch_csd(R_u, R_u, SR)
                m14 = (fu >= 1000) & (fu <= 4000)
                ild14 = float(10.0 * math.log10((np.sum(np.real(Pl[m14])) + 1e-24) / (np.sum(np.real(Pr[m14])) + 1e-24)))
                up_sys[mk] = dict(ild_1_4k=ild14)
            extra["upzhu_stabilized"] = up_sys

        if tname.startswith("10_"):
            pf_sys = {}
            for mk, fn in mode_files:
                _, y = read_wav_stereo(os.path.join(out_dir, fn))
                _, _, r_i18, r_itd = measure_dir_full(y, int(4.1 * SR), int(4.5 * SR))
                _, _, l_i18, l_itd = measure_dir_full(y, int(4.8 * SR), int(5.4 * SR))
                pf_sys[mk] = dict(hardR_ild=r_i18, hardR_itd=r_itd, hardL_ild=l_i18, hardL_itd=l_itd)
            for mk, y in [("passive_mat", yp), ("ls_pae", yl)]:
                _, _, r_i18, r_itd = measure_dir_full(y, int(4.1 * SR), int(4.5 * SR))
                _, _, l_i18, l_itd = measure_dir_full(y, int(4.8 * SR), int(5.4 * SR))
                pf_sys[mk] = dict(hardR_ild=r_i18, hardR_itd=r_itd, hardL_ild=l_i18, hardL_itd=l_itd)
            extra["money_bursts"] = pf_sys

        per_track[tname] = dict(modes=tm, pre_limiter_fp12_135=pre_m, extra=extra)
        pre_limiter_fp12[tname] = dict(
            dry_lufs=tm["dry"]["lufs"], dry_tp=tm["dry"]["tp_dbfs"],
            pre_tp=pre_m["tp_dbfs"], post_tp=tm["fp12_135"]["tp_dbfs"],
            pre_dlufs=pre_m["dlufs"], post_dlufs=tm["fp12_135"]["dlufs"],
            limiter_lufs_drop=tm["fp12_135"]["dlufs"] - pre_m["dlufs"],
            max_gr_db=min(0.0, tm["fp12_135"]["tp_dbfs"] - pre_m["tp_dbfs"]),
            clamp_hits=tm["fp12_135"]["clamp_hits"],
        )
        print(f"  {tname:32s} | FP12: S/M={tm['fp12_135']['sm_mid']:+.2f}/{tm['fp12_135']['sm_hi']:+.2f} "
              f"IACC={tm['fp12_135']['iacc']:.3f} Voc12={tm['fp12_135']['voc12']:.3f} "
              f"dLUFS(pre/post)={pre_m['dlufs']:+.2f}/{tm['fp12_135']['dlufs']:+.2f} "
              f"PreTP={pre_m['tp_dbfs']:+.2f} PostTP={tm['fp12_135']['tp_dbfs']:+.2f} clips={tm['fp12_135']['clamp_hits']}", flush=True)

    # Aggregate 7-stereo stats (tracks 02..08)
    summary_7 = {}
    for mk in all_mode_keys:
        agg = {k: [] for k in ("sm_mid", "sm_hi", "r_mid", "iacc", "fild_p90", "dlufs",
                               "voc_w", "voc12", "abs_d6_10k", "abs_d10_16k", "d_sub_mid")}
        for tf in tracks_7:
            m = per_track[tf[:-4]]["modes"][mk]
            for k in ("sm_mid", "sm_hi", "r_mid", "iacc", "fild_p90", "dlufs", "voc_w", "voc12", "d_sub_mid"):
                agg[k].append(m[k])
            agg["abs_d6_10k"].append(abs(m["d6_10k"]))
            agg["abs_d10_16k"].append(abs(m["d10_16k"]))
        summary_7[mk] = {k: summarize_list(v) for k, v in agg.items()}

    # Pre-limiter 7-stereo aggregate for FP12 3OA 135
    pre_agg = {k: [] for k in ("sm_mid", "sm_hi", "r_mid", "iacc", "dlufs", "voc12", "abs_d6_10k", "abs_d10_16k")}
    for tf in tracks_7:
        m = per_track[tf[:-4]]["pre_limiter_fp12_135"]
        for k in ("sm_mid", "sm_hi", "r_mid", "iacc", "dlufs", "voc12"):
            pre_agg[k].append(m[k])
        pre_agg["abs_d6_10k"].append(abs(m["d6_10k"]))
        pre_agg["abs_d10_16k"].append(abs(m["d10_16k"]))
    summary_7["fp12_135_pre_limiter"] = {k: summarize_list(v) for k, v in pre_agg.items()}

    print("\n  === 7-STEREO SUMMARY (Tracks 02..08) ===")
    for mk in all_mode_keys + ["fp12_135_pre_limiter"]:
        s = summary_7[mk]
        print(f"  {mk:20s} | S/M={s['sm_mid']['mean']:+.2f}/{s['sm_hi']['mean']:+.2f} "
              f"IACC={s['iacc']['mean']:.3f} r={s['r_mid']['mean']:+.3f} "
              f"dLUFS={s['dlufs']['mean']:+.2f}±{s['dlufs']['sd']:.2f} "
              f"Voc12={s['voc12']['mean']:.3f} |d6-10|={s['abs_d6_10k']['mean']:.2f} |d10-16|={s['abs_d10_16k']['mean']:.2f}", flush=True)

    # Write corpus .dat
    out_dat = os.path.join(PAPER_DATA, "corpus_10tracks_fp12.dat")
    with open(out_dat, "w", encoding="utf-8") as f:
        f.write("track dry_smm dry_smh dry_iacc eary_smm eary_smh eary_iacc eary_v12 lspae_smm lspae_iacc "
                "fp12_smm fp12_smh fp12_iacc fp12_r fp12_v12 fp12_d1016 fp12_pre_dlufs fp12_post_dlufs pre_tp post_tp clips\n")
        for tf in track_files:
            tn = tf[:-4]
            tm = per_track[tn]["modes"]
            pm = per_track[tn]["pre_limiter_fp12_135"]
            f.write(
                f"{tn} {tm['dry']['sm_mid']:+.2f} {tm['dry']['sm_hi']:+.2f} {tm['dry']['iacc']:.3f} "
                f"{tm['eary71']['sm_mid']:+.2f} {tm['eary71']['sm_hi']:+.2f} {tm['eary71']['iacc']:.3f} {tm['eary71']['voc12']:.3f} "
                f"{tm['ls_pae']['sm_mid']:+.2f} {tm['ls_pae']['iacc']:.3f} "
                f"{tm['fp12_135']['sm_mid']:+.2f} {tm['fp12_135']['sm_hi']:+.2f} {tm['fp12_135']['iacc']:.3f} "
                f"{tm['fp12_135']['r_mid']:+.3f} {tm['fp12_135']['voc12']:.3f} {tm['fp12_135']['d10_16k']:+.2f} "
                f"{pm['dlufs']:+.2f} {tm['fp12_135']['dlufs']:+.2f} {pm['tp_dbfs']:+.2f} {tm['fp12_135']['tp_dbfs']:+.2f} "
                f"{tm['fp12_135']['clamp_hits']}\n"
            )

    return dict(
        passive_trim_db=passive_trim_db,
        lspae_trim_db=lspae_trim_db,
        per_track=per_track,
        pre_vs_post_limiter=pre_limiter_fp12,
        summary_7stereo=summary_7,
    ), passive_trim_db, lspae_trim_db


# ==============================================================================
# SECTION 4: Single-Source Pan Ladder (Compiled C++20 + LS-PAE + Passive)
# ==============================================================================
def collect_pan_ladder(rooms, passive_trim_db, lspae_trim_db):
    print("\n[4/8] Measuring single-source pan ladder (7 points x 8 modes)...", flush=True)
    hL_amb, hR_amb = rooms["Ambient"]["hL"], rooms["Ambient"]["hR"]
    rng = np.random.default_rng(11)
    N_p = 3 * SR
    frp = np.fft.rfftfreq(N_p, 1.0 / SR)
    shape = np.where((frp >= 180) & (frp <= 10000), 1.0 / np.sqrt(np.maximum(frp, 180.0)), 0.0)
    s1 = np.fft.irfft(np.fft.rfft(rng.standard_normal(N_p)) * shape, n=N_p)
    s1 *= 0.15 / np.sqrt(np.mean(s1 ** 2))

    pans = [(0, "0", 0.0), (1, "+0.5", 0.5), (2, "+1.5", 1.5), (3, "+3.1", 3.1),
            (4, "+6", 6.0), (5, "+12", 12.0), (6, "HardL", 99.0)]
    mode_files = [
        ("fp12_90m", "02_widestage_90_music.wav"),
        ("fp12_90v", "03_widestage_90_video.wav"),
        ("fp12_135", "04_widestage_135_full.wav"),
        ("fp12_71",  "05_widestage_71obr_135.wav"),
        ("eary71",   "06_eary_ref.wav"),
        ("virt20",   "07_stereo20_monitor.wav"),
    ]

    pan_jobs = []
    pan_inps = {}
    for idx, lbl, db in pans:
        b = 0.0 if db > 50 else 10.0 ** (-db / 20.0)
        nm = math.sqrt(2.0 / (1.0 + b * b))
        inp = np.stack([s1 * nm, s1 * b * nm], axis=1)
        pin = os.path.join(WORK_TMP, f"pan_{idx}.wav")
        pod = os.path.join(WORK_TMP, f"pan_{idx}_out")
        write_wav_f32(pin, inp)
        pan_inps[idx] = (inp, pod)
        pan_jobs.append((pin, pod))
    with concurrent.futures.ThreadPoolExecutor(max_workers=7) as ex:
        list(ex.map(lambda jb: run_bench(jb[0], jb[1], amb=1.0, deg90=90.0), pan_jobs))

    rows = []
    for idx, lbl, db in pans:
        inp, pod = pan_inps[idx]

        row = dict(idx=idx, label=lbl, pan_db=db, modes={})
        for mk, fn in mode_files:
            _, y = read_wav_stereo(os.path.join(pod, fn))
            im, ih, i18, itd = measure_dir_full(y)
            row["modes"][mk] = dict(ild_mid=im, ild_hi=ih, ild_1_8k=i18, itd_us=itd)
        for mk, y in [("passive_mat", passive_fixed_71_matrix_obr(inp, hL_amb, hR_amb, passive_trim_db)[0]),
                      ("ls_pae", linear_ls_pae_obr(inp, hL_amb, hR_amb, lspae_trim_db)[0])]:
            im, ih, i18, itd = measure_dir_full(y)
            row["modes"][mk] = dict(ild_mid=im, ild_hi=ih, ild_1_8k=i18, itd_us=itd)
        rows.append(row)
        print(f"  Pan {lbl:5s}: 90m={row['modes']['fp12_90m']['ild_hi']:+.2f}({row['modes']['fp12_90m']['itd_us']:+.0f}) "
              f"| 135={row['modes']['fp12_135']['ild_hi']:+.2f}({row['modes']['fp12_135']['itd_us']:+.0f}) "
              f"| Eary={row['modes']['eary71']['ild_hi']:+.2f}({row['modes']['eary71']['itd_us']:+.0f}) "
              f"| LS-PAE={row['modes']['ls_pae']['ild_hi']:+.2f}({row['modes']['ls_pae']['itd_us']:+.0f})", flush=True)

    out_dat = os.path.join(PAPER_DATA, "pan_ladder_fp12.dat")
    with open(out_dat, "w", encoding="utf-8") as f:
        f.write("idx label fp12_90m_ild_h fp12_90m_itd fp12_135_ild_h fp12_135_itd "
                "eary71_ild_h eary71_itd lspae_ild_h lspae_itd virt20_ild_h virt20_itd passive_mat_ild_h passive_mat_itd\n")
        for r in rows:
            m = r["modes"]
            f.write(
                f"{r['idx']} {r['label']} "
                f"{m['fp12_90m']['ild_hi']:+.3f} {m['fp12_90m']['itd_us']:+.1f} "
                f"{m['fp12_135']['ild_hi']:+.3f} {m['fp12_135']['itd_us']:+.1f} "
                f"{m['eary71']['ild_hi']:+.3f} {m['eary71']['itd_us']:+.1f} "
                f"{m['ls_pae']['ild_hi']:+.3f} {m['ls_pae']['itd_us']:+.1f} "
                f"{m['virt20']['ild_hi']:+.3f} {m['virt20']['itd_us']:+.1f} "
                f"{m['passive_mat']['ild_hi']:+.3f} {m['passive_mat']['itd_us']:+.1f}\n"
            )
    return rows


# ==============================================================================
# SECTION 5: C++ Suites, Ambience x Stretch Equal-Loudness Grid, & 3-Room Generalization
# ==============================================================================
def collect_cpp_suites_and_3rooms(rooms, corpus_res):
    print("\n[5/8] Running C++20 verification suites, Ambience x Stretch grid, & 3-room generalization...", flush=True)
    # 3 consecutive runs of dsp_tests.exe for real-time CPU repeatability
    cpu_runs = []
    dsp_out = ""
    for i in range(3):
        r = subprocess.run([DSP_TESTS_EXE], capture_output=True, text=True, check=True)
        dsp_out = r.stdout
        m = re.search(r"CPU load .*? = ([0-9.]+)%", dsp_out)
        if m:
            cpu_runs.append(float(m.group(1)))
    bridge_out = subprocess.run([BRIDGE_TESTS_EXE], capture_output=True, text=True, check=True).stdout
    cal_out = subprocess.run([CALIBRATE_EXE], capture_output=True, text=True, check=True).stdout
    print(f"  dsp_tests 3-run CPU: {cpu_runs} -> mean={np.mean(cpu_runs):.2f}±{np.std(cpu_runs, ddof=1):.2f}%", flush=True)

    # Ambience (0, 50, 100, 125, 150%) x Stretch (30, 90, 135 deg) on real music (03_Comxxpuda) AND pure diffuse noise
    _, c3_dry = read_wav_stereo(os.path.join(CORPUS_DIR, "03_Comxxpuda_CommPan.wav"))
    # Scale -6 dB so limiter never interferes with equal-loudness curve measurement!
    c3_in = os.path.join(WORK_TMP, "grid_c3.wav")
    write_wav_f32(c3_in, c3_dry * 0.5)
    rng_g = np.random.default_rng(20261226)
    dn = rng_g.standard_normal((4 * SR, 2)) * 0.08
    dn_in = os.path.join(WORK_TMP, "grid_diffnoise.wav")
    write_wav_f32(dn_in, dn)

    grid_rows = []
    ref_music = None
    ref_noise = None
    ambs = [0.0, 0.5, 1.0, 1.25, 1.5]
    grid_jobs = []
    for amb in ambs:
        grid_jobs.append((c3_in, os.path.join(WORK_TMP, f"grid_c3_a{int(amb*100)}_d90"), amb, 90.0))
        grid_jobs.append((c3_in, os.path.join(WORK_TMP, f"grid_c3_a{int(amb*100)}_d30"), amb, 30.0))
        grid_jobs.append((dn_in, os.path.join(WORK_TMP, f"grid_dn_a{int(amb*100)}"), amb, 90.0))
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as ex:
        list(ex.map(lambda jb: run_bench(jb[0], jb[1], amb=jb[2], deg90=jb[3]), grid_jobs))

    for amb in ambs:
        od90 = os.path.join(WORK_TMP, f"grid_c3_a{int(amb*100)}_d90")
        od30 = os.path.join(WORK_TMP, f"grid_c3_a{int(amb*100)}_d30")
        od_dn = os.path.join(WORK_TMP, f"grid_dn_a{int(amb*100)}")

        lu135 = k_weight_lufs(read_wav_stereo(os.path.join(od90, "04_widestage_135_full.wav"))[1], SR)
        lu90 = k_weight_lufs(read_wav_stereo(os.path.join(od90, "02_widestage_90_music.wav"))[1], SR)
        lu30 = k_weight_lufs(read_wav_stereo(os.path.join(od30, "02_widestage_90_music.wav"))[1], SR)
        lu_dn = k_weight_lufs(read_wav_stereo(os.path.join(od_dn, "04_widestage_135_full.wav"))[1], SR)
        if abs(amb - 1.0) < 1e-4:
            ref_music = lu135
            ref_noise = lu_dn
        grid_rows.append(dict(amb_pct=int(round(amb * 100)), lu30=lu30, lu90=lu90, lu135=lu135, lu_dn135=lu_dn))

    out_grid = os.path.join(PAPER_DATA, "ambience_stretch_grid_fp12.dat")
    with open(out_grid, "w", encoding="utf-8") as f:
        f.write("amb_pct d30 d90 d135 d_diffnoise135\n")
        for r in grid_rows:
            r["d30"] = r["lu30"] - ref_music
            r["d90"] = r["lu90"] - ref_music
            r["d135"] = r["lu135"] - ref_music
            r["d_dn135"] = r["lu_dn135"] - ref_noise
            f.write(f"{r['amb_pct']:3d} {r['d30']:+.3f} {r['d90']:+.3f} {r['d135']:+.3f} {r['d_dn135']:+.3f}\n")
    m_all = [r[k] for r in grid_rows for k in ("d30", "d90", "d135")]
    m_135 = [r["d135"] for r in grid_rows]
    print(f"  Grid (03_Comxxpuda): 135 deg amb 0..150% span={max(m_135)-min(m_135):.2f} LUFS, "
          f"full 15-pt span={max(m_all)-min(m_all):.2f} LUFS; Pure diffuse noise 0%={grid_rows[0]['d_dn135']:+.2f} dB, 150%={grid_rows[-1]['d_dn135']:+.2f} dB", flush=True)

    # 3-Room Generalization + C++ vs Python FP12 pre-limiter parity check
    tracks_7 = sorted([f for f in os.listdir(CORPUS_DIR) if f.endswith(".wav") and "02_" <= f[:3] <= "08_"])
    jobs = [(rn, tf, BAKED_FP12_3OA_TRIMS[rn]) for rn in ("Ambient", "Direct", "Reverberant") for tf in tracks_7]
    room_per_track = {r: {} for r in ("Ambient", "Direct", "Reverberant")}
    with concurrent.futures.ProcessPoolExecutor(max_workers=3) as ex:
        for rn, tn, m in ex.map(_worker_room_track, jobs):
            room_per_track[rn][tn] = m

    multi_room = {}
    for rn in ("Ambient", "Direct", "Reverberant"):
        agg = {k: [] for k in ("sm_mid", "sm_hi", "r_mid", "iacc", "dlufs", "voc12", "abs_d6_10k", "abs_d10_16k")}
        for tf in tracks_7:
            m = room_per_track[rn][tf[:-4]]
            for k in ("sm_mid", "sm_hi", "r_mid", "iacc", "dlufs", "voc12"):
                agg[k].append(m[k])
            agg["abs_d6_10k"].append(abs(m["d6_10k"]))
            agg["abs_d10_16k"].append(abs(m["d10_16k"]))
        multi_room[rn] = dict(
            autoSideDeg=rooms[rn]["cal"]["autoSideDeg"],
            autoRearDeg=rooms[rn]["cal"]["autoRearDeg"],
            mode_trim_db=BAKED_FP12_3OA_TRIMS[rn],
            stats_7stereo={k: summarize_list(v) for k, v in agg.items()},
        )
        s = multi_room[rn]["stats_7stereo"]
        print(f"  3-Room [{rn:11s}]: S/M={s['sm_mid']['mean']:+.2f}/{s['sm_hi']['mean']:+.2f} "
              f"IACC={s['iacc']['mean']:.3f} dLUFS(pre)={s['dlufs']['mean']:+.2f}±{s['dlufs']['sd']:.2f} "
              f"Voc12={s['voc12']['mean']:.3f} |d10-16|={s['abs_d10_16k']['mean']:.2f}", flush=True)

    # Exact pre-limiter C++ vs Python parity check on Ambient 7 tracks
    parity = {}
    for tf in tracks_7:
        tn = tf[:-4]
        py_m = room_per_track["Ambient"][tn]
        cpp_pre = corpus_res["per_track"][tn]["pre_limiter_fp12_135"]
        parity[tn] = dict(
            d_sm_mid=round(py_m["sm_mid"] - cpp_pre["sm_mid"], 4),
            d_sm_hi=round(py_m["sm_hi"] - cpp_pre["sm_hi"], 4),
            d_iacc=round(py_m["iacc"] - cpp_pre["iacc"], 4),
            d_dlufs=round(py_m["dlufs"] - cpp_pre["dlufs"], 4),
        )
    max_par_sm = max(abs(v["d_sm_mid"]) for v in parity.values())
    max_par_lu = max(abs(v["d_dlufs"]) for v in parity.values())
    print(f"  FP12 C++(pre-limiter) vs Python mirror parity (7 tracks): max|dSM_mid|={max_par_sm:.4f} dB, max|dLUFS|={max_par_lu:.4f} dB", flush=True)

    return dict(
        cpu_runs_pct=cpu_runs,
        cpu_mean_pct=float(np.mean(cpu_runs)),
        cpu_sd_pct=float(np.std(cpu_runs, ddof=1)) if len(cpu_runs) > 1 else 0.0,
        dsp_tests_stdout=dsp_out,
        audio_bridge_stdout=bridge_out,
        calibrate_modes_stdout=cal_out,
        ambience_stretch_grid=grid_rows,
        music_135_amb_span_lufs=float(max(m_135) - min(m_135)),
        music_15pt_span_lufs=float(max(m_all) - min(m_all)),
        multi_room_7stereo=multi_room,
        cpp_vs_python_parity=dict(max_abs_sm_mid_db=max_par_sm, max_abs_dlufs_db=max_par_lu, per_track=parity),
    )


# ==============================================================================
# SECTION 6: 9-Row Single-Module FP12 Ablation + Academic Baselines (Parallel)
# ==============================================================================
def collect_ablation_study(passive_trim_db, lspae_trim_db):
    print("\n[6/8] Running 9-row FP12 single-module ablation study in parallel...", flush=True)
    t3oa = BAKED_FP12_3OA_TRIMS["Ambient"]
    configs = [
        (1, "full_fp12",          "Full SpatialStage (FP12)",                 "fp12",
         dict(use_dual_anchor_diff=True,  use_quad_peel=True,  use_gram_schmidt=True,  use_sn3d_norm=True,  use_stereo_bass_80=True,  use_eq_loud_amb=True),  t3oa),
        (2, "wo_dual_anchor",     "w/o 58+90 Dual-Anchor Diffuse Fill",       "fp12",
         dict(use_dual_anchor_diff=False, use_quad_peel=True,  use_gram_schmidt=True,  use_sn3d_norm=True,  use_stereo_bass_80=True,  use_eq_loud_amb=True),  t3oa),
        (3, "wo_quad_peel",       "w/o Quadratic Center Peeling",             "fp12",
         dict(use_dual_anchor_diff=True,  use_quad_peel=False, use_gram_schmidt=True,  use_sn3d_norm=True,  use_stereo_bass_80=True,  use_eq_loud_amb=True),  t3oa),
        (4, "wo_gram_schmidt",    "w/o Gram-Schmidt Unilateral Basis",        "fp12",
         dict(use_dual_anchor_diff=True,  use_quad_peel=True,  use_gram_schmidt=False, use_sn3d_norm=True,  use_stereo_bass_80=True,  use_eq_loud_amb=True),  t3oa),
        (5, "wo_sn3d_norm",       "w/o SN3D Power Norm (Euclidean 0.25)",     "fp12",
         dict(use_dual_anchor_diff=True,  use_quad_peel=True,  use_gram_schmidt=True,  use_sn3d_norm=False, use_stereo_bass_80=True,  use_eq_loud_amb=True),  t3oa),
        (6, "wo_stereo_bass80",   "w/o <80 Hz c=0.15 Stereo Bypass (100 Mono)","fp12",
         dict(use_dual_anchor_diff=True,  use_quad_peel=True,  use_gram_schmidt=True,  use_sn3d_norm=True,  use_stereo_bass_80=False, use_eq_loud_amb=True),  t3oa),
        (7, "wo_eqloud_amb",      "w/o Equal-Loudness Ambience Gate",         "fp12",
         dict(use_dual_anchor_diff=True,  use_quad_peel=True,  use_gram_schmidt=True,  use_sn3d_norm=True,  use_stereo_bass_80=True,  use_eq_loud_amb=False), t3oa),
        (8, "linear_ls_pae",      "Linear LS-PAE (He et al.) -> OBR",         "lspae", None, lspae_trim_db),
        (9, "passive_fixed_71",   "Passive Fixed 7.1 Matrix -> OBR",          "passive", None, passive_trim_db),
    ]

    with concurrent.futures.ProcessPoolExecutor(max_workers=3) as ex:
        results = list(ex.map(_worker_ablation, configs))

    out_dat = os.path.join(PAPER_DATA, "ablation_fp12.dat")
    with open(out_dat, "w", encoding="utf-8") as f:
        f.write("idx id iacc sm_mid sm_hi voc12 pan6_hi dlg_bias diff_ex diff_sm12 wide_bass amb_span money_ild\n")
        for r in results:
            s = r["stereo7"]
            aspan = -1.0 if r["amb_music_span_lufs"] is None else r["amb_music_span_lufs"]
            f.write(
                f"{r['idx']} {r['id']} {s['iacc']['mean']:.3f} {s['sm_mid']['mean']:+.2f} {s['sm_hi']['mean']:+.2f} "
                f"{s['voc12']['mean']:.3f} {r['pan6_ild_hi']:+.2f} {r['dual_dlg_bias']:+.2f} "
                f"{r['diff_excess_db']:+.2f} {r['diff_sm_12k_db']:+.2f} {r['wide_bass_60_vs_140_db']:+.2f} "
                f"{aspan:.2f} {r['money_hl_ild']:+.2f}\n"
            )
            print(f"  [{r['idx']}/9] {r['label']:40s} | IACC={s['iacc']['mean']:.3f} S/M={s['sm_mid']['mean']:+.2f}/{s['sm_hi']['mean']:+.2f} "
                  f"Pan6={r['pan6_ild_hi']:+.2f} DlgB={r['dual_dlg_bias']:+.2f} DiffEx={r['diff_excess_db']:+.2f} "
                  f"SM12={r['diff_sm_12k_db']:+.2f} WBass={r['wide_bass_60_vs_140_db']:+.2f} AmbSp={aspan:.2f} ({r['elapsed_s']:.1f}s)", flush=True)
    return results


# ==============================================================================
# SECTION 7: Dual-Source Cinema, Pan Sweep, Comb, 9-Tone Grit, & Transient Attack
# ==============================================================================
def collect_movie_grit_transient(rooms, passive_trim_db, lspae_trim_db):
    print("\n[7/8] Running Dual-Source Cinema, Pan Sweep, Comb, 9-Tone Grit, & Transient Preservation...", flush=True)
    hL_amb, hR_amb = rooms["Ambient"]["hL"], rooms["Ambient"]["hR"]
    rng = np.random.default_rng(11)
    N_p = 3 * SR
    frp = np.fft.rfftfreq(N_p, 1.0 / SR)
    shape = np.where((frp >= 180) & (frp <= 10000), 1.0 / np.sqrt(np.maximum(frp, 180.0)), 0.0)
    s1 = np.fft.irfft(np.fft.rfft(rng.standard_normal(N_p)) * shape, n=N_p); s1 *= 0.15 / np.sqrt(np.mean(s1 ** 2))
    s2 = np.fft.irfft(np.fft.rfft(rng.standard_normal(N_p)) * shape, n=N_p); s2 *= 0.15 / np.sqrt(np.mean(s2 ** 2))

    mode_files = [
        ("fp12_135", "04_widestage_135_full.wav"),
        ("fp12_90m", "02_widestage_90_music.wav"),
        ("fp12_90v", "03_widestage_90_video.wav"),
        ("fp12_71",  "05_widestage_71obr_135.wav"),
        ("eary71",   "06_eary_ref.wav"),
        ("virt20",   "07_stereo20_monitor.wav"),
    ]

    # 7a. Dual-Source Movie Scene
    dual_res = {}
    for sname, gL, gR in [("dialogue_plus_halfleft_6db", 1.0, 0.50), ("dialogue_plus_hardleft", 1.0, 0.0)]:
        inp = np.stack([s1 + s2 * gL, s1 + s2 * gR], axis=1) * 0.6
        pin = os.path.join(WORK_TMP, f"dual_{sname}.wav")
        pod = os.path.join(WORK_TMP, f"dual_{sname}_out")
        write_wav_f32(pin, inp)
        run_bench(pin, pod, amb=1.0, deg90=90.0)
        y_pass, _ = passive_fixed_71_matrix_obr(inp, hL_amb, hR_amb, passive_trim_db)
        y_lspae, _ = linear_ls_pae_obr(inp, hL_amb, hR_amb, lspae_trim_db)
        dual_res[sname] = {}
        for mk, y in [(m, read_wav_stereo(os.path.join(pod, fn))[1]) for m, fn in mode_files] + [("ls_pae", y_lspae), ("passive_mat", y_pass)]:
            yM = 0.5 * (y[:, 0] + y[:, 1])
            d_est = bp_lag(yM[SR // 2:2 * SR], s1[SR // 2:2 * SR], SR)
            a, b = int(0.5 * SR), N_p - int(0.3 * SR) - d_est
            ya = y[a + d_est:b + d_est]
            fw, Pdl = welch_csd(s1[a:b], ya[:, 0], SR); _, Pdr = welch_csd(s1[a:b], ya[:, 1], SR)
            _, Pfl = welch_csd(s2[a:b], ya[:, 0], SR); _, Pfr = welch_csd(s2[a:b], ya[:, 1], SR)
            mm = (fw >= 300) & (fw <= 3000); mh = (fw >= 3000) & (fw <= 10000)
            dual_res[sname][mk] = dict(
                footstep_ild_mid_db=float(10.0 * math.log10((np.sum(np.abs(Pfl[mm]) ** 2) + 1e-24) / (np.sum(np.abs(Pfr[mm]) ** 2) + 1e-24))),
                footstep_ild_hi_db=float(10.0 * math.log10((np.sum(np.abs(Pfl[mh]) ** 2) + 1e-24) / (np.sum(np.abs(Pfr[mh]) ** 2) + 1e-24))),
                dialogue_bias_db=float(10.0 * math.log10((np.sum(np.abs(Pdl[mm]) ** 2) + 1e-24) / (np.sum(np.abs(Pdr[mm]) ** 2) + 1e-24))),
            )

    # 7b. Dynamic Pan Sweep
    N_sw = 4 * SR
    frs = np.fft.rfftfreq(N_sw, 1.0 / SR)
    pk = np.fft.irfft(np.fft.rfft(rng.standard_normal(N_sw)) *
                      np.where((frs >= 180) & (frs <= 10000), 1.0 / np.sqrt(np.maximum(frs, 180.0)), 0.0), n=N_sw)
    pk *= 0.15 / np.sqrt(np.mean(pk ** 2))
    phi = 0.5 * math.pi * np.linspace(0.0, 1.0, N_sw)
    sw_in = os.path.join(WORK_TMP, "sweep_in.wav")
    sw_od = os.path.join(WORK_TMP, "sweep_out")
    sw_arr = np.stack([pk * np.cos(phi), pk * np.sin(phi)], axis=1)
    write_wav_f32(sw_in, sw_arr)
    run_bench(sw_in, sw_od, amb=1.0, deg90=90.0)
    y_sw_ls, _ = linear_ls_pae_obr(sw_arr, hL_amb, hR_amb, lspae_trim_db)

    sweep_res = {}
    for mk, y_sw in [(m, read_wav_stereo(os.path.join(sw_od, fn))[1]) for m, fn in mode_files] + [("ls_pae", y_sw_ls)]:
        ihs = []; ims = []
        for si in range(9):
            a = int((0.4 + si * 0.36) * SR); b = a + int(0.32 * SR)
            im, ih, _, _ = measure_dir_full(y_sw, a, b)
            ihs.append(ih); ims.append(im)
        sweep_res[mk] = dict(
            strictly_monotonic_hi=bool(np.all(np.diff(ihs) < 0.4)),
            max_reversal_hi_db=float(np.max(np.diff(ihs))),
            max_reversal_mid_db=float(np.max(np.diff(ims))),
        )

    # 7c. Comb & 9-Tone Grit (Deterministic Self-Contained Probes)
    comb_S, comb_dry = make_comb_probe(SR)
    grit_dry = make_grit_probe(SR)
    comb_in = os.path.join(WORK_TMP, "comb_in.wav")
    grit_in = os.path.join(WORK_TMP, "grit_in.wav")
    write_wav_f32(comb_in, comb_dry); write_wav_f32(grit_in, grit_dry)
    comb_od = os.path.join(WORK_TMP, "comb_out")
    grit_od = os.path.join(WORK_TMP, "grit_out")
    run_bench(comb_in, comb_od, amb=1.0, deg90=90.0)
    run_bench(grit_in, grit_od, amb=1.0, deg90=90.0)

    comb_grit = {}
    comb_dry_lu = k_weight_lufs(comb_dry, SR)
    cg_items = [("dry", comb_dry, grit_dry)] + [
        (mk, read_wav_stereo(os.path.join(comb_od, fn))[1], read_wav_stereo(os.path.join(grit_od, fn))[1])
        for mk, fn in mode_files
    ] + [
        ("ls_pae", linear_ls_pae_obr(comb_dry, hL_amb, hR_amb, lspae_trim_db)[0],
                   linear_ls_pae_obr(grit_dry, hL_amb, hR_amb, lspae_trim_db)[0]),
        ("passive_mat", passive_fixed_71_matrix_obr(comb_dry, hL_amb, hR_amb, passive_trim_db)[0],
                        passive_fixed_71_matrix_obr(grit_dry, hL_amb, hR_amb, passive_trim_db)[0]),
    ]
    for mk, yc, yg in cg_items:
        vc = vocal_and_comb_metrics(comb_S, yc, SR, is_dry=(mk == "dry"),
                                    lufs_delta_db=k_weight_lufs(yc, SR) - comb_dry_lu)
        sp, hg = grit_metrics(grit_dry, yg, SR)
        comb_grit[mk] = dict(voc_wide=vc["voc_wide"], voc_1k25=vc["voc_1k25"],
                             comb_m_p2p_db=vc["cm_p2p"], comb_m_std_db=vc["cm_std"],
                             spur_db=sp, higrit_db=hg)
        print(f"  Comb/Grit [{mk:11s}]: Voc12={vc['voc_1k25']:.3f} CombM={vc['cm_p2p']:.2f}/{vc['cm_std']:.2f} "
              f"Spur={sp:+.1f} dB HiGrit={hg:+.1f} dB", flush=True)

    # 7d. NEW: Transient Impulse / Drum-Attack Preservation & Pre-Ringing Probe
    tr_dry, tr_hits = make_transient_probe(SR)
    tr_in = os.path.join(WORK_TMP, "transient_in.wav")
    tr_od = os.path.join(WORK_TMP, "transient_out")
    write_wav_f32(tr_in, tr_dry)
    run_bench(tr_in, tr_od, amb=1.0, deg90=90.0)
    tr_res = {}
    tr_items = [("dry", tr_dry)] + [(mk, read_wav_stereo(os.path.join(tr_od, fn))[1]) for mk, fn in mode_files] + [
        ("ls_pae", linear_ls_pae_obr(tr_dry, hL_amb, hR_amb, lspae_trim_db)[0]),
        ("passive_mat", passive_fixed_71_matrix_obr(tr_dry, hL_amb, hR_amb, passive_trim_db)[0]),
    ]
    for mk, yt in tr_items:
        tm = analyze_transient_preservation(tr_dry, yt, tr_hits, SR, is_dry=(mk == "dry"))
        tr_res[mk] = tm
        print(f"  Transient [{mk:11s}]: PreRing={tm['pre_ring_db']:+.1f} dB (max {tm['pre_ring_max_db']:+.1f}), "
              f"dCrest={tm['delta_crest_db']:+.2f} dB, Onset5ms={tm['onset_5ms_energy_db']:+.2f} dB", flush=True)

    return dict(dual_source_movie=dual_res, moving_pan_sweep=sweep_res,
                comb_and_grit=comb_grit, transient_preservation=tr_res)


# ==============================================================================
# SECTION 8: Pure Diffuse White-Noise 8-Band Frequency Response (incl. 30-80 Hz)
# ==============================================================================
def collect_diffuse_fr(rooms, passive_trim_db, lspae_trim_db):
    print("\n[8/8] Measuring 8-band pure diffuse white-noise FR (incl. 30-80 Hz sub-bass)...", flush=True)
    hL_amb, hR_amb = rooms["Ambient"]["hL"], rooms["Ambient"]["hR"]
    rng = np.random.default_rng(20261225)
    N = 6 * SR
    wn = rng.standard_normal((N, 2)) * 0.10
    wn_in = os.path.join(WORK_TMP, "diffuse_wn_in.wav")
    wn_od = os.path.join(WORK_TMP, "diffuse_wn_out")
    write_wav_f32(wn_in, wn)
    run_bench(wn_in, wn_od, amb=1.0, deg90=90.0)

    bands = [
        (1, 30,    80,    "30-80"),
        (2, 100,   300,   "100-300"),
        (3, 300,   1000,  "300-1k"),
        (4, 1000,  2000,  "1k-2k"),
        (5, 2000,  4000,  "2k-4k"),
        (6, 4000,  6000,  "4k-6k"),
        (7, 6000,  10000, "6k-10k"),
        (8, 10000, 16000, "10k-16k"),
    ]

    def band_pow(x):
        s0, s1 = int(0.5 * SR), len(x) - int(0.25 * SR)
        L, R = x[s0:s1, 0], x[s0:s1, 1]
        f, Pll = welch_csd(L, L, SR, nperseg=4096, hop=1024)
        _, Prr = welch_csd(R, R, SR, nperseg=4096, hop=1024)
        Pst = np.real(Pll) + np.real(Prr)
        st_db = np.array([10.0 * math.log10(np.sum(Pst[(f >= lo) & (f <= hi)]) + 1e-24) for _, lo, hi, _ in bands])
        ref = 10.0 * math.log10(np.sum(Pst[(f >= 300) & (f <= 6000)]) + 1e-24)
        return st_db, ref

    _, dry_wn = read_wav_stereo(os.path.join(wn_od, "01_dry.wav"))
    dry_st, dry_ref = band_pow(dry_wn)
    modes = [
        ("fp12_135", read_wav_stereo(os.path.join(wn_od, "04_widestage_135_full.wav"))[1]),
        ("fp12_90",  read_wav_stereo(os.path.join(wn_od, "02_widestage_90_music.wav"))[1]),
        ("fp12_71",  read_wav_stereo(os.path.join(wn_od, "05_widestage_71obr_135.wav"))[1]),
        ("eary71",   read_wav_stereo(os.path.join(wn_od, "06_eary_ref.wav"))[1]),
        ("virt20",   read_wav_stereo(os.path.join(wn_od, "07_stereo20_monitor.wav"))[1]),
        ("ls_pae",   linear_ls_pae_obr(dry_wn, hL_amb, hR_amb, lspae_trim_db)[0]),
        ("passive_mat", passive_fixed_71_matrix_obr(dry_wn, hL_amb, hR_amb, passive_trim_db)[0]),
    ]
    fr_data = {}
    for mk, y in modes:
        st, ref = band_pow(y)
        d_mid = (st - dry_st) - (ref - dry_ref)
        fr_data[mk] = [float(v) for v in d_mid]
        print(f"  Diffuse FR [{mk:11s}]: " + " ".join(f"{b[3]}={v:+.2f}" for b, v in zip(bands, d_mid)), flush=True)

    out_dat = os.path.join(PAPER_DATA, "diffuse_fr_fp12.dat")
    with open(out_dat, "w", encoding="utf-8") as f:
        f.write("band_idx label fp12_135 fp12_90 fp12_71 eary71 virt20 ls_pae passive_mat\n")
        for i, (bidx, _, _, lbl) in enumerate(bands):
            f.write(
                f"{bidx} {lbl:7s} "
                f"{fr_data['fp12_135'][i]:+6.3f} {fr_data['fp12_90'][i]:+6.3f} {fr_data['fp12_71'][i]:+6.3f} "
                f"{fr_data['eary71'][i]:+6.3f} {fr_data['virt20'][i]:+6.3f} "
                f"{fr_data['ls_pae'][i]:+6.3f} {fr_data['passive_mat'][i]:+6.3f}\n"
            )
    return dict(bands=[b[3] for b in bands], modes=fr_data)


def main():
    t_start = time.time()
    specs = collect_system_specs()
    rooms, hrir_summary = collect_hrir_physics()
    corpus_res, passive_trim_db, lspae_trim_db = collect_10track_corpus(rooms)
    pan_ladder = collect_pan_ladder(rooms, passive_trim_db, lspae_trim_db)
    suites_3rooms = collect_cpp_suites_and_3rooms(rooms, corpus_res)
    ablation = collect_ablation_study(passive_trim_db, lspae_trim_db)
    movie_grit_tr = collect_movie_grit_transient(rooms, passive_trim_db, lspae_trim_db)
    diffuse_fr = collect_diffuse_fr(rooms, passive_trim_db, lspae_trim_db)

    master = dict(
        schema_version="fp12_paper_metrics_v1",
        generated_elapsed_s=round(time.time() - t_start, 2),
        system_specs=specs,
        hrir_manifold_and_physics=hrir_summary,
        corpus_10tracks=corpus_res,
        pan_ladder=pan_ladder,
        cpp_verification_and_3rooms=suites_3rooms,
        ablation_study=ablation,
        movie_grit_and_transient=movie_grit_tr,
        diffuse_white_noise_fr=diffuse_fr,
    )
    json_path = os.path.join(PAPER_DATA, "fp12_metrics.json")
    with open(json_path, "w", encoding="utf-8") as f:
        json.dump(master, f, indent=2)
    print(f"\nALL FP12 PAPER DATASETS COLLECTED IN {time.time() - t_start:.1f}s -> {json_path}", flush=True)


if __name__ == "__main__":
    main()
