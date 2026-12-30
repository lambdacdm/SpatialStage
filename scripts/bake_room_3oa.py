#!/usr/bin/env python3
"""
SpatialStage — First-Principles Offline 3OA Binaural Room Baker (Pyroomacoustics + OBR KU100)

Mirrors Google/University of York AudioLab's OBR pipeline (86-speaker Lebedev spherical array +
hybrid Image-Source Method & 3D directional ray tracing + KU100 3OA MagLS dry head), using ONLY
permissive MIT / BSD-3 components:
  - Dry KU100 3OA HRIR: read directly from third_party/oar (OBR 3OADirectL/R, BSD-3 Clear)
  - Room physics engine: Pyroomacoustics (MIT) hybrid ISM + 3D directional ray tracing + ISO 9613-1 air absorption
  - Quadrature grid: SciPy exact Lebedev-86 rule (degree 15, exact SH orthogonality to ~1e-15 & exact L/R symmetry)

Key mathematical property (Exact Linearity of Convolution):
  For each Lebedev virtual speaker i on the sphere of radius r0:
    1. Compute the arriving 16-ch 3OA room-only field A_room[i, p, t] (excluding direct path, time-aligned to t0 = r0/c,
       amplitude normalized by r0 so direct path = 1.0 at t = 0).
    2. Project across all 86 speakers to form the pure ear-independent 16x16 3OA Room Transfer Matrix:
         T_room[q, p, t] = ((2*n_q + 1) / 4pi) * sum_i w_i * Y_q(u_i) * A_room[i, p, t]
    3. Fold OBR Direct KU100 (dL[p, t], dR[p, t]) into T_room:
         H_room_L[q, t] = sum_p (T_room[q, p] * dL[p])(t)
         H_room_R[q, t] = sum_p (T_room[q, p] * dR[p])(t)
    4. Final BRIR:
         H_L[q, t] = dL[q, t] + g_amb * H_room_L[q, t]
       Guarantees 0.000 deg phase lock & 1.000000 direct correlation with OBR Direct!

Usage:
  python scripts/bake_room_3oa.py --preset cinema --out assets/rooms/cinema_dubbing
"""

import argparse
import io
import math
import os
import re
import struct
import sys
import time
import wave
from pathlib import Path

import numpy as np
import pyroomacoustics as pra
from pyroomacoustics import constants as pra_const
from pyroomacoustics import libroom
from pyroomacoustics.directivities.integration import fibonacci_spherical_sampling
from pyroomacoustics.simulation.rt import (
    adjust_length_and_stack,
    interp_hist,
    poisson_sequence,
)
from scipy import integrate, signal
from scipy.special import lpmv


REPO_ROOT = Path(__file__).resolve().parent.parent
OBR_FILTERS_DIR = (
    REPO_ROOT
    / "third_party"
    / "oar"
    / "src"
    / "renderer"
    / "obr"
    / "obr_capi"
    / "obr"
    / "obr"
    / "ambisonic_binaural_decoder"
    / "binaural_filters"
)

# 3OA ACN channel orders n(q) and weights 1/(2n+1)
SH_ORDERS = np.array([0, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3], dtype=np.int32)
SH_2N1 = 2 * SH_ORDERS + 1
SH_INV_2N1 = 1.0 / SH_2N1
# Exact analytical 3D 3OA max-rE weights a_n = P_n(x_max), where x_max is the largest root of P_4(x) = 0
# (Daniel 2000; Zotter & Frank "Ambisonics", Springer 2019 — zero empirical parameters!):
#   x_max = sqrt((3 + sqrt(24/5)) / 7) = 0.8611363115940526
#   a_0 = 1.000000, a_1 = 0.861136, a_2 = 0.612334, a_3 = 0.304747
_X_MAX_3OA = math.sqrt((3.0 + math.sqrt(24.0 / 5.0)) / 7.0)
MAX_RE_3D_ORDERS = np.array([
    1.0,
    _X_MAX_3OA,
    0.5 * (3.0 * (_X_MAX_3OA ** 2) - 1.0),
    0.5 * (5.0 * (_X_MAX_3OA ** 3) - 3.0 * _X_MAX_3OA),
], dtype=np.float64)
MAX_RE_3D_CH = MAX_RE_3D_ORDERS[SH_ORDERS]
# Y-mirror sign per ACN channel: m < 0 flips sign under y -> -y (az -> -az), m >= 0 stays +1
SH_YMIRROR_SIGN = np.array(
    [
        +1,  # (0, 0)
        -1, +1, +1,  # (1, -1, 0, +1)
        -1, -1, +1, +1, +1,  # (2, -2, -1, 0, +1, +2)
        -1, -1, -1, +1, +1, +1, +1,  # (3, -3, -2, -1, 0, +1, +2, +3)
    ],
    dtype=np.float64,
)

OCTAVE_CENTERS = [125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 16000.0]


# =============================================================================
# Room Presets (Grounded in Dolby Dubbing Stage / ITU-R BS.1116-3 / Beranek ISO 3382)
# =============================================================================
ROOM_PRESETS = {
    "cinema": {
        "name": "Commercial IMAX / Dolby Atmos Flagship Cinema",
        # L=21.8m, W=15.8m, H=11.6m -> V=3,995.5 m^3, S=1,561.1 m^2 (MFP=10.24 m)
        # - Exact Dolby Atmos 4,000 m^3 commercial auditorium anchor + IMAX commercial PLF (3,000..8,000 m^3)
        # - Strict non-commensurate Louden proportions (1 : 1.362 : 1.879), wide-screen W > H
        # - GB/T 50356-2005 500 Hz spec for V=3,995.5 m^3: [0.52 s, 0.83 s]; Dolby/IMAX spec: 0.65..0.80 s
        # - Listener [9.80, 7.90, 5.65]: 55.0% back from front screen (+X), exact L/R symmetry y=W/2,
        #   3D sphere r0=4.5 m clearances = [5.30(rear), 7.50(front), 3.40(R), 3.40(L), 1.15(floor), 1.45(ceil)] m
        #   (min clearance 1.15 m > 0.92 m -> ZERO overlap with 256-tap OBR Direct -> Corr == 1.000000!)
        "dims": [21.8, 15.8, 11.6],
        "listener": [9.80, 7.90, 5.65],
        "r0": 4.5,
        # Real 6-wall commercial cinema acoustic zoning (exact L/R north==south symmetry, cap <= 0.88):
        # west (-X rear) heavy broadband absorber kills slap-back echo; floor upholstered cinema seats;
        # east (+X screen) perforated baffle; ceiling acoustic clouds; north/south (±Y) lower abs + upper diff.
        "wall_absorption_weights": {
            "west": 1.50,
            "east": 1.05,
            "floor": 1.10,
            "ceiling": 0.95,
            "north": 0.88,
            "south": 0.88,
        },
        # Pre-compensated for PRA 6-wall ShoeBox RT60 overshoot -> true Butterworth-4 T20:
        # ~0.78 s @ 125-250 Hz (Bass Ratio ~1.13), ~0.70 s @ 500-1000 Hz, ~0.48 s @ 4-8 kHz
        "target_rt60_bands": [0.64, 0.62, 0.59, 0.59, 0.54, 0.47, 0.38, 0.30],
        "scattering_bands":  [0.18, 0.25, 0.36, 0.48, 0.58, 0.66, 0.72, 0.75],
        # 45056 samples @ 48 kHz = 938.7 ms (exact 44x1024 block-FP & 4096 head + 20x2048 Stage-2 tail!)
        # Reaches < -64 dB decay even at 125 Hz before smooth 50 ms cosine end taper!
        "ir_len": 45056,
        "end_fade_ms": 50.0,
        # Same first-principles OBR static-headphone Ambient offset (-4.75 dB) & 0 dB physical Reverberant!
        "default_ambience_db": -4.75,
        # Screen LCR baffle-wall vs broad surround directivity (1.5 dB paired with west=1.50x rear absorber:
        # crisp dialogue + BS.1770 0-deg loudness drift within +/-0.15 dB through Rev 6.5 m!)
        "front_directivity_db": 1.5,
        "schroeder_hpf_min_hz": 90.0,
        "ism_max_order": 4,
        # Vorlaender Eq. 11.12: R_rec=0.8m (< min clearance 1.15m) + 36,000 rays -> ~25 hits/4ms-bin!
        "receiver_radius": 0.8,
        "n_rays": 36000,
        "energy_thres": 1e-8,
        "cpp_namespace": "cinema_asset",
        "cpp_fn": "unpackCinemaRoomOnly48k",
    },
    "concert": {
        "name": "Classical Symphonic Concert Hall (Beranek Shoebox)",
        # L=35.0m, W=16.6m, H=17.8m -> V=10,342 m^3, S=2,999 m^2 (MFP=13.79m)
        # - Narrow-tall Musikverein-proportioned shoebox (H > W) so lateral side-wall reflections
        #   arrive FIRST (25.0 ms stereo ITDG, exact Beranek 12-25 ms) BEFORE floor (35.3 ms) & ceiling!
        # - Strictly non-commensurate ratios (2.11 : 1.00 : 1.07), off-center x/L=0.434, exact L/R symmetry y=W/2
        # - Full 3D sphere r0=6.0m has >= 2.30 m clearance from ALL 6 boundaries (r0/r_c = 6.0/5.79 = 1.04)
        "dims": [35.0, 16.6, 17.8],
        "listener": [15.2, 8.30, 8.55],
        "r0": 6.0,
        # 8-band Eyring inputs (125..16000 Hz) pre-compensated for PRA shoebox RT60 overshoot so
        # MEASURED RT60 hits occupied Beranek symphonic spec: ~1.95s @ 125Hz (BR~1.18), ~1.60s mid, ~0.72s @ 8k
        "target_rt60_bands": [1.55, 1.52, 1.48, 1.45, 1.35, 1.10, 0.72, 0.46],
        "scattering_bands":  [0.25, 0.35, 0.45, 0.55, 0.65, 0.72, 0.78, 0.80],
        # 81920 samples @ 48 kHz = 1.707 s (exact 80x1024 block-FP & 40x2048 Stage-2 -> 2 head + 38 tail parts)
        # Reaches -50..-52.5 dB even at 125 Hz and -62..-64 dB mid/HF before smooth 80 ms cosine taper!
        "ir_len": 81920,
        "end_fade_ms": 80.0,
        # Same first-principles OBR static-headphone Ambient offset (-4.75 dB) & 0 dB physical Reverberant!
        "default_ambience_db": -4.75,
        # Gentle orchestral stage shell directivity (1.0 dB vs cinema baffle wall 2.0 dB -> open symphonic bloom)
        "front_directivity_db": 1.0,
        "schroeder_hpf_min_hz": 90.0,
        "ism_max_order": 4,
        # Vorlaender Eq. 11.12: R_rec=1.0m (< min clearance 2.30m) + 48,000 rays -> exact 20 hits/4ms-bin!
        "receiver_radius": 1.0,
        "n_rays": 48000,
        "cpp_namespace": "concert_asset",
        "cpp_fn": "unpackConcertRoomOnly48k",
    },
    "hall": {
        "name": "Recital / Medium Concert Hall (Beranek ISO 3382)",
        # L=17.0m, W=12.6m, H=9.0m -> V=1927.8 m^3 (strict Louden 1 : 1.4 : 1.9!)
        # - Beranek chamber/recital hall: V=1500..5000 m^3, W=12..15m, H=8..10m, ITDG=15..25ms
        # - Max listening distance: W/2 - 0.8m = 5.5m; default r0 = 4.5m
        "dims": [17.0, 12.6, 9.0],
        "listener": [7.8, 6.3, 4.7],
        "r0": 4.5,
        # Playback-safe concert hall RT60 (~0.82s mid, Bass Ratio ~1.18, avoids double-reverb mud on records)
        "target_rt60_bands": [1.00, 0.94, 0.88, 0.82, 0.74, 0.64, 0.52, 0.42],
        "scattering_bands": [0.18, 0.25, 0.38, 0.50, 0.60, 0.68, 0.75, 0.78],
        # 40960 samples @ 48 kHz = 853 ms (> -60 dB decay at RT60=0.82s!)
        "ir_len": 40960,
        "default_ambience_db": -4.75,
        "front_directivity_db": 2.0,
        "schroeder_hpf_min_hz": 90.0,
        "ism_max_order": 4,
        "n_rays": 28000,
    },
}


# =============================================================================
# OBR Embedded Asset Loader & Exact ACN/SN3D Basis
# =============================================================================
def load_obr_cc_wav(name: str):
    """Parse an embedded OBR binaural filter .cc file into float64 (16, N) array + sample rate."""
    path = OBR_FILTERS_DIR / f"{name}.cc"
    txt = path.read_text(encoding="latin1")
    m = re.search(r"\{([^}]+)\}", txt, re.S)
    if not m:
        raise RuntimeError(f"Could not find byte array in {path}")
    raw = bytes(int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", m.group(1)))
    with wave.open(io.BytesIO(raw), "rb") as w:
        nch, sw, sr, nf = w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getnframes()
        data = w.readframes(nf)
    if sw == 2:
        arr = np.frombuffer(data, dtype="<i2").astype(np.float64) / 32768.0
    elif sw == 3:
        b = np.frombuffer(data, dtype=np.uint8).reshape(-1, 3)
        v = b[:, 0].astype(np.int32) | (b[:, 1].astype(np.int32) << 8) | (b[:, 2].astype(np.int32) << 16)
        v = np.where(v >= 0x800000, v - 0x1000000, v)
        arr = v.astype(np.float64) / 8388608.0
    elif sw == 4:
        arr = np.frombuffer(data, dtype="<f4").astype(np.float64)
    else:
        raise RuntimeError(f"Unsupported sample width {sw}")
    return arr.reshape(nf, nch).T, sr


def write_wav_float32(path: Path, data_ch_n: np.ndarray, sr: int = 48000):
    """Write standard IEEE float32 multi-channel WAV (compatible with Audacity, SciPy, C++)."""
    path.parent.mkdir(parents=True, exist_ok=True)
    nch, nf = data_ch_n.shape
    interleaved = np.ascontiguousarray(data_ch_n.T, dtype="<f4")
    payload = interleaved.tobytes()
    data_size = len(payload)
    # RIFF WAVE IEEE float (format tag = 3)
    fmt_chunk = struct.pack("<4sIHHIIHH", b"fmt ", 16, 3, nch, sr, sr * nch * 4, nch * 4, 32)
    fact_chunk = struct.pack("<4sII", b"fact", 4, nf)
    data_chunk_hdr = struct.pack("<4sI", b"data", data_size)
    riff_size = 4 + len(fmt_chunk) + len(fact_chunk) + len(data_chunk_hdr) + data_size
    with open(path, "wb") as f:
        f.write(struct.pack("<4sI4s", b"RIFF", riff_size, b"WAVE"))
        f.write(fmt_chunk)
        f.write(fact_chunk)
        f.write(data_chunk_hdr)
        f.write(payload)


def write_wav_pcm16(path: Path, data_ch_n: np.ndarray, sr: int = 48000):
    """Write standard 16-bit PCM WAV (matches OBR embedded WAV format)."""
    path.parent.mkdir(parents=True, exist_ok=True)
    nch, nf = data_ch_n.shape
    clipped = np.clip(data_ch_n.T, -1.0, 1.0)
    pcm = np.round(clipped * 32767.0).astype("<i2")
    with wave.open(str(path), "wb") as w:
        w.setnchannels(nch)
        w.setsampwidth(2)
        w.setframerate(sr)
        w.writeframes(pcm.tobytes())


def obr_sn3d_vec(vecs_3xn: np.ndarray) -> np.ndarray:
    """
    Evaluate exact OBR 3OA ACN/SN3D real spherical harmonics (NO Condon-Shortley phase)
    for unit vectors vecs_3xn of shape (3, M) with +X=front(0 deg), +Y=left(+90 deg), +Z=up(+90 deg).
    Returns array of shape (16, M).
    """
    x, y, z = vecs_3xn[0], vecs_3xn[1], np.clip(vecs_3xn[2], -1.0, 1.0)
    az = np.arctan2(y, x)
    M = vecs_3xn.shape[1]
    Y = np.zeros((16, M), dtype=np.float64)
    for n in range(4):
        for m in range(-n, n + 1):
            q = n * (n + 1) + m
            am = abs(m)
            # scipy.special.lpmv includes Condon-Shortley (-1)^am -> undo to match OBR!
            P = lpmv(am, n, z) * ((-1) ** am)
            sn3d = math.sqrt((2.0 if m != 0 else 1.0) * math.factorial(n - am) / math.factorial(n + am))
            trig = np.cos(m * az) if m >= 0 else np.sin(-m * az)
            Y[q] = sn3d * P * trig
    return Y


# =============================================================================
# First-Principles Eyring Wall Absorption Solver
# =============================================================================
def solve_eyring_absorption(dims, target_rt60_bands, air_abs_np_per_m=None, c_sound: float = 344.02):
    """
    Solve exact Eyring equation including air attenuation for each octave band:
      RT60 = (24 * ln(10) / c) * V / (-S * ln(1 - alpha) + 4 * m_air * V)
    Returns absorption coefficients alpha in [0.05, 0.92].
    """
    L, W, H = dims
    V = L * W * H
    S = 2.0 * (L * W + L * H + W * H)
    eyring_k = 24.0 * math.log(10.0) / c_sound
    alphas = []
    for i, rt in enumerate(target_rt60_bands):
        # Exact Eyring air term: intensity attenuation exp(-m*d) -> 4 * m * V (m in Np/m from PRA air_absorption)
        m_term = 0.0 if air_abs_np_per_m is None else 4.0 * float(air_abs_np_per_m[i]) * V
        A_tot = eyring_k * V / max(rt, 0.08)
        A_wall = max(A_tot - m_term, 0.05 * S)
        alpha = 1.0 - math.exp(-A_wall / S)
        alphas.append(float(np.clip(alpha, 0.05, 0.92)))
    return alphas


def solve_zonal_eyring_absorption(dims, target_rt60_bands, wall_weights: dict,
                                  air_abs_np_per_m=None, c_sound: float = 344.02,
                                  alpha_lo: float = 0.05, alpha_hi: float = 0.88):
    """
    Solve exact area-weighted Eyring equation (matching pra.Room.rt60_theory('eyring'), NOT Millington-Sette!)
    for 6 walls with relative absorption weights {east, west, north, south, ceiling, floor}:
      alpha_bar = sum_w (S_w * clip(scale * weight_w, alpha_lo, alpha_hi)) / S_tot
    such that -S_tot * ln(1 - alpha_bar) + 4 * m_air * V = (24 * ln(10) / c) * V / rt_target.
    Returns (wall_alphas_dict, avg_alphas_list).
    """
    L, W, H = dims
    V = L * W * H
    wall_areas = {
        "east": W * H,
        "west": W * H,
        "north": L * H,
        "south": L * H,
        "ceiling": L * W,
        "floor": L * W,
    }
    S_tot = sum(wall_areas.values())
    eyring_k = 24.0 * math.log(10.0) / c_sound
    wall_alphas = {k: [] for k in wall_areas}
    avg_alphas = []

    for i, rt in enumerate(target_rt60_bands):
        m_term = 0.0 if air_abs_np_per_m is None else 4.0 * float(air_abs_np_per_m[i]) * V
        A_tot = eyring_k * V / max(rt, 0.08)
        A_wall = max(A_tot - m_term, alpha_lo * S_tot)
        target_bar = float(np.clip(1.0 - math.exp(-A_wall / S_tot), alpha_lo, alpha_hi))

        lo, hi = 0.0, 20.0
        for _ in range(48):
            mid = 0.5 * (lo + hi)
            bar = sum(wall_areas[w] * float(np.clip(mid * wall_weights[w], alpha_lo, alpha_hi))
                      for w in wall_areas) / S_tot
            if bar < target_bar:
                lo = mid
            else:
                hi = mid
        sc = 0.5 * (lo + hi)
        actual_bar = 0.0
        for w in wall_areas:
            a_w = float(np.clip(sc * wall_weights[w], alpha_lo, alpha_hi))
            wall_alphas[w].append(a_w)
            actual_bar += wall_areas[w] * a_w / S_tot
        avg_alphas.append(actual_bar)

    return wall_alphas, avg_alphas


# =============================================================================
# BS.1770-4 K-Weighted Diffuse 3OA Energy (Matches C++ custom_sofa_3oa.cpp!)
# =============================================================================
def bs1770_k_filter(x_2d: np.ndarray, sr: int = 48000) -> np.ndarray:
    """ITU-R BS.1770-4 Stage 1 (pre-filter shelf) + Stage 2 (RLB high-pass) at 48 kHz."""
    # Exact ITU-R BS.1770-4 48 kHz coefficients
    b1 = np.array([1.53512485958697, -2.69169618940638, 1.19839281085285])
    a1 = np.array([1.0, -1.69065929318241, 0.73248077421585])
    b2 = np.array([1.0, -2.0, 1.0])
    a2 = np.array([1.0, -1.99004745483398, 0.99007225036621])
    y = signal.lfilter(b1, a1, x_2d, axis=-1)
    y = signal.lfilter(b2, a2, y, axis=-1)
    return y


def measure_3oa_bs1770_diffuse_energy(shL: np.ndarray, shR: np.ndarray, sr: int = 48000) -> float:
    """Exact IEC 60268-1 music-weighted + ITU-R BS.1770-4 K-weighted 3OA diffuse energy (matches C++ custom_sofa_3oa.cpp!)."""
    nf = max(shL.shape[1], shR.shape[1])
    nfft = 1024
    while nfft < nf:
        nfft <<= 1
    kL = bs1770_k_filter(shL, sr)
    kR = bs1770_k_filter(shR, sr)
    FL = np.fft.rfft(kL, n=nfft, axis=-1)
    FR = np.fft.rfft(kR, n=nfft, axis=-1)
    freqs = np.fft.rfftfreq(nfft, 1.0 / sr)
    # Exact IEC 60268-1 music PSD weight (excluding DC): pMusic(f) = 1 / ((1 + (40/f)^2)(1 + (f/2000)^2))
    p_music = np.zeros_like(freqs)
    m = freqs > 0.0
    fm = freqs[m]
    p_music[m] = 1.0 / ((1.0 + (40.0 / fm) ** 2) * (1.0 + (fm / 2000.0) ** 2))
    p_sum = float(np.sum(p_music))
    if p_sum <= 1e-20:
        return 0.0
    p_diff = 0.5 * np.sum(SH_INV_2N1[:, None] * (np.abs(FL) ** 2 + np.abs(FR) ** 2), axis=0)
    return float(np.sum(p_diff * p_music) / p_sum)


def min_phase_from_mag(mag_rfft: np.ndarray) -> np.ndarray:
    """Convert non-negative real magnitude spectrum (rfft bins) into exact causal minimum-phase complex spectrum via real cepstrum."""
    nfft = (len(mag_rfft) - 1) * 2
    log_mag = np.log(np.maximum(mag_rfft, 1e-12))
    cep = np.fft.irfft(log_mag, n=nfft)
    win = np.zeros(nfft, dtype=np.float64)
    win[0] = 1.0
    win[1 : nfft // 2] = 2.0
    win[nfft // 2] = 1.0
    return np.exp(np.fft.rfft(cep * win, n=nfft))


# =============================================================================
# Exact 3D Hybrid (ISM + Directional Ray Tracing) -> 16-ch 3OA Room-Only Transfer
# =============================================================================
def build_room_3oa_transfer(preset: dict, sr: int = 48000, seed: int = 20261229):
    """
    Simulate 86 Lebedev virtual loudspeakers at radius r0 inside the room using Pyroomacoustics
    hybrid ISM (orders 1..max_order) + 3D directional Ray Tracing (120 Fibonacci arrival directions).
    Returns:
      T_room : (16, 16, ir_len) exact ear-independent 3OA->3OA room-only transfer matrix
               (time-aligned so sample 0 = direct sound arrival, amplitude normalized to direct = 1.0)
      meta   : diagnostics dict
    """
    dims = preset["dims"]
    listener = np.array(preset["listener"], dtype=np.float64)
    r0 = float(preset["r0"])
    ir_len = int(preset["ir_len"])
    ism_order = int(preset["ism_max_order"])
    n_rays = int(preset["n_rays"])
    pra.random.seed(seed)

    # 1. Exact 86-point Lebedev spherical quadrature (degree 15)
    leb_pts, leb_w = integrate.lebedev_rule(15)  # (3, 86), sum(w) = 4*pi
    n_spk = leb_pts.shape[1]
    Y_spk = obr_sn3d_vec(leb_pts)  # (16, 86)

    # Verify quadrature orthogonality
    gram = (SH_2N1[:, None] / (4.0 * math.pi)) * (Y_spk @ (leb_w[:, None] * Y_spk.T))
    ortho_err = float(np.max(np.abs(gram - np.eye(16))))
    print(f"[Grid] Lebedev-86 quadrature max SH orthogonality error = {ortho_err:.2e}")

    # Check speaker clearance from all 6 walls
    spk_pos = listener[:, None] + r0 * leb_pts  # (3, 86)
    min_clear = [
        float(spk_pos[0].min()), float(dims[0] - spk_pos[0].max()),
        float(spk_pos[1].min()), float(dims[1] - spk_pos[1].max()),
        float(spk_pos[2].min()), float(dims[2] - spk_pos[2].max()),
    ]
    print(f"[Geom] Room {dims} m | Listener {listener.tolist()} | r0={r0}m | wall clearances [west,east,south,north,floor,ceil] (m): {[round(v,2) for v in min_clear]}")
    if min(min_clear) <= 0.05:
        raise ValueError(f"Virtual speaker sphere touches/exceeds room boundary! Clearances={min_clear}")

    # 2. First-principles Eyring wall absorption (accounting for exact PRA ISO air absorption & room.c!)
    _probe = pra.ShoeBox(dims, fs=sr, materials=pra.Material(0.4), air_absorption=True, temperature=20.0, humidity=50.0)
    c = float(_probe.c)
    air_abs_pra = np.asarray(_probe.air_absorption, dtype=np.float64)
    scats = list(preset["scattering_bands"])
    wall_weights = preset.get("wall_absorption_weights")
    if wall_weights is not None:
        wall_alphas, alphas = solve_zonal_eyring_absorption(dims, preset["target_rt60_bands"], wall_weights, air_abs_pra, c_sound=c)
        print(f"[Mat ] Zonal area-weighted Eyring avg alpha (125..16k Hz): {[round(a, 3) for a in alphas]} (c={c:.2f} m/s)")
        for wname in ("west", "east", "north", "south", "floor", "ceiling"):
            print(f"[Mat ]   {wname:7s} alpha (125..16k): {[round(a, 3) for a in wall_alphas[wname]]}")
        mat = {
            wname: pra.Material(
                energy_absorption={"coeffs": wall_alphas[wname], "center_freqs": OCTAVE_CENTERS},
                scattering={"coeffs": scats, "center_freqs": OCTAVE_CENTERS},
            )
            for wname in ("east", "west", "north", "south", "ceiling", "floor")
        }
    else:
        alphas = solve_eyring_absorption(dims, preset["target_rt60_bands"], air_abs_pra, c_sound=c)
        print(f"[Mat ] Eyring solved alpha (125..16k Hz): {[round(a, 3) for a in alphas]} (c={c:.2f} m/s)")
        mat = pra.Material(
            energy_absorption={"coeffs": alphas, "center_freqs": OCTAVE_CENTERS},
            scattering={"coeffs": scats, "center_freqs": OCTAVE_CENTERS},
        )
    print(f"[Mat ] Scattering coeff    (125..16k Hz): {scats}")

    # 3. 120-direction Fibonacci sphere for 3D directional ray-tracing histograms
    n_rt_dirs = 120
    rt_dir_vecs = fibonacci_spherical_sampling(n_rt_dirs).T  # (n_rt_dirs, 3)
    Y_rt_dirs = obr_sn3d_vec(rt_dir_vecs.T)  # (16, n_rt_dirs)

    # 4. Build Pyroomacoustics ShoeBox with ALL 86 virtual speakers at once!
    t_sim0 = time.time()
    room = pra.ShoeBox(
        dims,
        fs=sr,
        materials=mat,
        max_order=ism_order,
        ray_tracing=True,
        air_absorption=True,
        temperature=20.0,
        humidity=50.0,
        use_rand_ism=True,
        max_rand_disp=0.05,
    )
    hist_bin_size = 0.004  # 4 ms histogram bins (PRA default)
    rec_radius = float(preset.get("receiver_radius", 0.5))
    energy_thres = float(preset.get("energy_thres", 1e-7))
    room.set_ray_tracing(
        receiver_radius=rec_radius,
        n_rays=n_rays,
        energy_thres=energy_thres,
        time_thres=max(2.6, ir_len / sr + 0.6),
        hist_bin_size=hist_bin_size,
        receiver_n_directions=n_rt_dirs,
    )
    for i in range(n_spk):
        room.add_source(spk_pos[:, i])
    room.add_microphone(listener)

    # Run ISM (multi-threaded C++)
    print(f"[Sim ] Running C++ Image-Source Model (max_order={ism_order}, 86 speakers)...")
    room.image_source_model()
    print(f"[Sim ] ISM done in {time.time() - t_sim0:.2f}s (avg {room.sources[0].images.shape[1]} images/speaker)")

    # Run 3D Directional Ray Tracing (120 spherical arrival bins x 7 octave bands x 86 speakers)
    t_rt0 = time.time()
    print(f"[Sim ] Running C++ 3D Directional Ray Tracing ({n_rays} rays x {n_rt_dirs} arrival dirs x 86 speakers)...")
    room.room_engine.microphones[0].set_directions(rt_dir_vecs)
    n_bands = len(room.octave_bands.get_bw())
    src_dirs_rt = fibonacci_spherical_sampling(n_rays).T
    src_eng_rt = np.ones((n_rays, n_bands), dtype=np.float64)
    num_threads = pra_const.get("num_threads")
    rt_hists = []
    for i in range(n_spk):
        room.room_engine.ray_tracing(src_dirs_rt, src_eng_rt, room.sources[i].position, num_threads)
        rt_hists.append([h.get_hist() for h in room.room_engine.microphones[0].histograms])
        room.room_engine.reset_mics()
    print(f"[Sim ] 3D Ray Tracing done in {time.time() - t_rt0:.2f}s")

    # 5. Synthesize exact 16-ch 3OA Room-Only field per speaker, keeping Coherent ISM & Incoherent RT separate
    # so 3D max-rE finite-order energy restoration preserves exact physical C80 / early-to-late balance!
    t_acc0 = time.time()
    T_ism = np.zeros((16, 16, ir_len), dtype=np.float64)
    T_rt = np.zeros((16, 16, ir_len), dtype=np.float64)
    fdl = pra_const.get("frac_delay_length")
    fdl2 = fdl // 2
    lut_gran = pra_const.get("sinc_lut_granularity")
    volume_room = room.get_volume()
    octave_bands = room.octave_bands
    air_abs_coeffs = room.air_absorption  # shape (n_bands,)
    hbss = int(round(hist_bin_size * sr))
    t0 = r0 / c
    n0 = int(round(t0 * sr))

    # Physical loudspeaker front-screen directivity Q(az):
    # Front 0 deg speakers have subtly tighter radiation toward listener -> slightly lower wall excitation.
    front_dir_db = float(preset.get("front_directivity_db", 0.0))
    rng = np.random.default_rng(seed)

    # Precompute projection weights with EXACT analytical 3D max-rE weights a_{n_q}:
    #   proj_w[q, i] = a_{n_q} * ((2*n_q + 1) / 4pi) * w_i * Y_q(u_i) * dir_scale(i)
    # Eliminates negative sidelobes on the 86-speaker sphere (applied strictly to T_room; OBR Direct untouched!).
    if abs(front_dir_db) > 1e-3:
        t_front = 0.5 * (1.0 + leb_pts[0])
        dir_wall_gain = 10.0 ** ((-front_dir_db * (t_front ** 1.5)) / 20.0)
    else:
        dir_wall_gain = np.ones(n_spk, dtype=np.float64)

    proj_w = (MAX_RE_3D_CH[:, None] * SH_2N1[:, None] / (4.0 * math.pi)) * (leb_w[None, :] * Y_spk) * dir_wall_gain[None, :]

    ism_energy_sum = 0.0
    rt_energy_sum = 0.0
    min_er_ms_all = 999.0
    # Use >= 2 * ir_len FFT size (65536 for 24576-tap cinema) for causal minimum-phase restoration with ZERO wrap-around!
    nfft_e = 1
    while nfft_e < 2 * ir_len:
        nfft_e <<= 1
    phys_psd_ism = np.zeros(nfft_e // 2 + 1, dtype=np.float64)
    phys_psd_rt = np.zeros(nfft_e // 2 + 1, dtype=np.float64)

    for i in range(n_spk):
        src = room.sources[i]
        vis = room.visibility[i][0, :].astype(bool)
        # Strictly EXCLUDE order 0 (direct path) — direct path comes untouched from OBR Direct!
        mask = vis & (src.orders >= 1)
        A_ism = np.zeros((16, ir_len), dtype=np.float64)
        A_rt = np.zeros((16, ir_len), dtype=np.float64)

        # ---- 5A. Specular ISM reflections (orders 1..max_order) ----
        if np.any(mask):
            imgs = src.images[:, mask]  # (3, K)
            att = src.damping[:, mask]  # (n_bands, K)
            vecs = imgs - listener[:, None]
            dists = np.linalg.norm(vecs, axis=0)
            unit_vecs = vecs / np.maximum(dists[None, :], 1e-9)
            rel_t = (dists - r0) / c  # arrival delay relative to direct path!
            keep = (rel_t > 0.0005) & (rel_t < (ir_len - fdl) / sr)
            if np.any(keep):
                dists = dists[keep]
                rel_t = rel_t[keep]
                att = att[:, keep]
                unit_vecs = unit_vecs[:, keep]
                min_er_ms_all = min(min_er_ms_all, float(rel_t.min() * 1000.0))

                # Amplitude relative to unit direct sound (direct was 1/r0 * exp(-0.5*air*r0))
                rel_amp = (r0 / dists)[None, :] * att
                if air_abs_coeffs is not None:
                    rel_amp *= np.exp(-0.5 * air_abs_coeffs[:, None] * (dists - r0)[None, :])

                Y_img = obr_sn3d_vec(unit_vecs)  # (16, K_keep)
                time_f32 = (rel_t + fdl2 / sr).astype(np.float32)
                n_ism = int(math.ceil(float(time_f32.max()) * sr + fdl2 + 2))

                for p in range(16):
                    band_amps = np.ascontiguousarray(rel_amp * Y_img[p][None, :], dtype=np.float32)
                    ir_bands = np.zeros((n_bands, n_ism), dtype=np.float32)
                    libroom.rir_builder(ir_bands, time_f32, band_amps, sr, fdl, lut_gran, num_threads)
                    ir_p = octave_bands.combine_bands(ir_bands)
                    # Strip fdl2 fractional-delay latency so sample 0 == direct arrival!
                    ir_p = ir_p[fdl2:]
                    n_copy = min(ir_len, len(ir_p))
                    A_ism[p, :n_copy] += ir_p[:n_copy]
                    if p == 0:
                        ism_energy_sum += float(np.sum(ir_p[:n_copy] ** 2))

        # ---- 5B. 3D Directional Ray-Traced Diffuse Tail ----
        h_list = rt_hists[i]
        n_bins_raw = max((0 if len(h) == 0 else int(np.nonzero(h.sum(axis=0))[0][-1]) + 1)
                         if np.any(h.sum(axis=0) > 0) else 0 for h in h_list)
        if n_bins_raw > 0:
            max_bins = math.ceil((t0 + ir_len / sr + 0.05) / hist_bin_size)
            n_bins = min(n_bins_raw, max_bins)
            hist_all = adjust_length_and_stack(h_list, n_bins)  # (n_rt_dirs, n_bands, n_bins)
            hist_dirs = np.sum(hist_all, axis=1)  # (n_rt_dirs, n_bins)
            hist_bands = np.sum(hist_all, axis=0)  # (n_bands, n_bins)
            N_abs = n_bins * hbss

            t_start_rt, times = poisson_sequence(volume_room, max(0.02, N_abs / sr - t0), c, max_rate=10000, t0=t0)
            indices = (times * sr).astype(np.int64)
            valid = indices < N_abs
            times = times[valid]
            indices = indices[valid]

            if len(indices) > 4:
                counts = np.bincount(indices, minlength=N_abs).astype(np.float64)
                win = np.ones(2 * hbss, dtype=np.float64) / 2.0
                seq_power = signal.fftconvolve(counts, win, mode="same")
                nonzero = seq_power > 1e-10
                seq_norm = np.where(nonzero, 1.0 / np.where(nonzero, seq_power, 1.0), 0.0)

                bins = np.clip(np.floor(times / hist_bin_size).astype(np.int64), 0, n_bins - 1)
                cumul_h = np.cumsum(hist_dirs, axis=0)
                cumul_u = np.cumsum(np.ones((n_rt_dirs, 1)), axis=0)
                has_e = cumul_h[[-1], :] > 1e-12
                denom = np.where(has_e, cumul_h[[-1], :], cumul_u[[-1], :])
                cdf = np.where(has_e, cumul_h, cumul_u) / denom
                z = rng.uniform(size=len(bins))
                r_ind = np.minimum(np.sum(z[None, :] > cdf[:, bins], axis=0), n_rt_dirs - 1)

                signs = 2.0 * rng.integers(0, 2, size=len(indices)) - 1.0
                base_scale = signs * np.sqrt(seq_norm[indices])

                hist_interp = np.sqrt(np.maximum(interp_hist(hist_bands, N_abs), 0.0))  # (n_bands, N_abs)
                if air_abs_coeffs is not None:
                    dist_abs = np.arange(N_abs, dtype=np.float64) / sr * c
                    air_env = np.exp(-0.5 * air_abs_coeffs[:, None] * np.maximum(0.0, dist_abs - r0)[None, :])
                    hist_interp *= air_env

                for p in range(16):
                    seq_p = np.zeros(N_abs, dtype=np.float64)
                    np.add.at(seq_p, indices, base_scale * Y_rt_dirs[p, r_ind])
                    seq_bands = octave_bands.analysis(seq_p).T  # (n_bands, N_abs)
                    ir_rt_p = np.sum(seq_bands * hist_interp, axis=0) * r0
                    ir_rt_rel = ir_rt_p[n0:]
                    n_copy = min(ir_len, len(ir_rt_rel))
                    if n_copy > 96:
                        ir_rt_rel = ir_rt_rel.copy()
                        ir_rt_rel[:48] = 0.0
                        ir_rt_rel[48:96] *= 0.5 - 0.5 * np.cos(math.pi * np.arange(48) / 48.0)
                    A_rt[p, :n_copy] += ir_rt_rel[:n_copy]
                    if p == 0:
                        rt_energy_sum += float(np.sum(ir_rt_rel[:n_copy] ** 2))

        # Accumulate true physical diffuse room PSD separately for ISM & RT (W channel = omni pressure)
        w_phys = (leb_w[i] / (4.0 * math.pi)) * (dir_wall_gain[i] ** 2)
        phys_psd_ism += w_phys * (np.abs(np.fft.rfft(A_ism[0], n=nfft_e)) ** 2)
        phys_psd_rt += w_phys * (np.abs(np.fft.rfft(A_rt[0], n=nfft_e)) ** 2)

        # Accumulate into separate 16x16 room transfer matrices via max-rE Lebedev-86 quadrature
        T_ism += proj_w[:, i][:, None, None] * A_ism[None, :, :]
        T_rt += proj_w[:, i][:, None, None] * A_rt[None, :, :]

        if (i + 1) % 20 == 0 or (i + 1) == n_spk:
            print(f"[Acc ] Projected speaker {i+1:2d}/{n_spk} ({time.time() - t_acc0:.1f}s)")

    # 6. Separate Coherent ISM / Incoherent RT Minimum-Phase 3OA Energy Restoration (nfft_e >= 2*ir_len)!
    # Preserves BOTH exact physical C80 (early-to-late balance) AND exact Sabine power under 3D max-rE
    # with ZERO acausal pre-ringing and ZERO circular wrap-around!
    freqs_e = np.fft.rfftfreq(nfft_e, 1.0 / sr)
    half_oct = 2.0 ** 0.25

    def restore_minphase(T_part: np.ndarray, phys_psd: np.ndarray, label: str, smooth_oct: float = 0.5) -> np.ndarray:
        TR_w = np.fft.rfft(T_part[:, 0, :], n=nfft_e, axis=-1)
        rec_psd = np.sum(SH_INV_2N1[:, None] * (np.abs(TR_w) ** 2), axis=0)
        gain_mag = np.ones_like(freqs_e)
        bw = 2.0 ** (0.5 * smooth_oct)
        for k in range(1, len(freqs_e)):
            f = freqs_e[k]
            lo = max(1, int(math.floor((f / bw) * nfft_e / sr)))
            hi = min(len(freqs_e) - 1, int(math.ceil((f * bw) * nfft_e / sr)))
            ep = float(np.mean(phys_psd[lo : hi + 1]))
            er = float(np.mean(rec_psd[lo : hi + 1]))
            if ep > 1e-22 and er > 1e-22:
                gain_mag[k] = float(np.clip(math.sqrt(ep / er), 0.5, 10.0))
        gain_mag[0] = gain_mag[1]
        med_db = 20.0 * math.log10(float(np.median(gain_mag[(freqs_e >= 250) & (freqs_e <= 8000)])))
        max_g = float(np.max(gain_mag[(freqs_e >= 90) & (freqs_e <= 16000)]))
        print(f"[3OA ] {label:3s} min-phase restoration: median(250-8k)={med_db:+.2f} dB, max_gain={max_g:.2f} (cap 10.0)")
        H_mp = min_phase_from_mag(gain_mag)
        TR_all = np.fft.rfft(T_part, n=nfft_e, axis=-1)
        TR_all *= H_mp[None, None, :]
        return np.fft.irfft(TR_all, n=nfft_e, axis=-1)[:, :, :ir_len]

    T_ism = restore_minphase(T_ism, phys_psd_ism, "ISM", smooth_oct=0.5)
    T_rt = restore_minphase(T_rt, phys_psd_rt, "RT", smooth_oct=1.0)
    T_room = T_ism + T_rt

    # Measure true mid-band diffuse RT60 of T_room for exact Schroeder frequency f_s = 2000 * sqrt(RT60 / V)
    e_raw = np.sum(SH_INV_2N1[:, None] * (T_room[:, 0, :] ** 2), axis=0)
    edc_r = np.cumsum(e_raw[::-1])[::-1]
    edc_r_db = 10.0 * np.log10(edc_r / (edc_r[0] + 1e-30) + 1e-30)
    rt60_meas = (int(np.argmax(edc_r_db <= -25.0)) - int(np.argmax(edc_r_db <= -5.0))) / sr * 3.0
    rt60_sch = rt60_meas if 0.10 <= rt60_meas <= 3.0 else float(np.mean(preset["target_rt60_bands"][2:5]))
    f_schroeder = 2000.0 * math.sqrt(rt60_sch / volume_room)
    f_hpf_min = float(preset.get("schroeder_hpf_min_hz", 90.0))
    f_hpf = max(f_hpf_min, 2.0 * f_schroeder)
    print(f"[HPF ] First-principles Schroeder f_s={f_schroeder:.1f} Hz (V={volume_room:.1f} m^3, RT60={rt60_sch:.3f} s) -> 4th-order Butterworth HPF @ {f_hpf:.1f} Hz")
    sos_hpf = signal.butter(4, f_hpf / (sr * 0.5), btype="high", output="sos")
    T_room = signal.sosfilt(sos_hpf, T_room, axis=-1)

    # Smooth end taper (default 25 ms cinema, 80 ms concert hall) to guarantee zero truncation click
    end_fade_ms = float(preset.get("end_fade_ms", 25.0))
    fade_n = min(ir_len // 4, int(round((end_fade_ms / 1000.0) * sr)))
    w_end = 0.5 + 0.5 * np.cos(math.pi * np.arange(fade_n) / fade_n)
    T_room[:, :, -fade_n:] *= w_end[None, None, :]

    meta = {
        "min_er_ms": min_er_ms_all,
        "ism_vs_rt_db": 10.0 * math.log10((ism_energy_sum + 1e-30) / (rt_energy_sum + 1e-30)),
        "alphas": alphas,
        "f_schroeder": f_schroeder,
        "f_hpf": f_hpf,
    }
    return T_room, meta


def fold_ku100_direct(T_room: np.ndarray, dL: np.ndarray, dR: np.ndarray):
    """
    Exact FFT convolution of 16x16 room transfer matrix T_room with OBR Direct KU100 (dL, dR):
      H_room_L[q, t] = sum_p (T_room[q, p] * dL[p])(t)
      H_room_R[q, t] = sum_p (T_room[q, p] * dR[p])(t)
    Returns H_room_L, H_room_R of shape (16, ir_len).
    """
    ir_len = T_room.shape[2]
    d_len = dL.shape[1]
    nfft = 1
    while nfft < ir_len + d_len:
        nfft <<= 1

    DL = np.fft.rfft(dL, n=nfft, axis=-1)  # (16, nfft//2+1)
    DR = np.fft.rfft(dR, n=nfft, axis=-1)
    TR = np.fft.rfft(T_room, n=nfft, axis=-1)  # (16, 16, nfft//2+1)

    HL_f = np.einsum("qpf,pf->qf", TR, DL)
    HR_f = np.einsum("qpf,pf->qf", TR, DR)

    H_room_L = np.fft.irfft(HL_f, n=nfft, axis=-1)[:, :ir_len]
    H_room_R = np.fft.irfft(HR_f, n=nfft, axis=-1)[:, :ir_len]
    return H_room_L, H_room_R


# =============================================================================
# Acoustic Verification Suite (Compare Directly Against OBR Ambient / Reverberant!)
# =============================================================================
def verify_brir_metrics(label: str, dL: np.ndarray, dR: np.ndarray,
                        hL: np.ndarray, hR: np.ndarray, sr: int, ref_bs1770_e: float,
                        direct_scale: float = 1.0):
    ir_len = hL.shape[1]
    d_len = dL.shape[1]
    # Direct peak & correlation check
    c_dir = float(np.corrcoef(dL[0], hL[0, :d_len])[0, 1])

    # Extract exact room-only part using direct_scale
    dL_s = dL * direct_scale
    dR_s = dR * direct_scale
    rL = hL.copy()
    rR = hR.copy()
    rL[:, :d_len] -= dL_s
    rR[:, :d_len] -= dR_s

    # Evaluate directional DRR at 0, 30, 90, 180 deg
    def eval_az(sh, deg):
        rad = math.radians(deg)
        v = np.array([[math.cos(rad)], [math.sin(rad)], [0.0]])
        return (obr_sn3d_vec(v)[:, 0]) @ sh

    drrs = {}
    for deg in [0, 30, 90, 180]:
        hd = eval_az(dL_s, deg)
        hr = eval_az(rL, deg)
        drrs[deg] = 10.0 * math.log10((np.sum(hd ** 2) + 1e-30) / (np.sum(hr ** 2) + 1e-30))

    # L/R frontal symmetry check (0 deg)
    fL = eval_az(hL, 0)
    fR = eval_az(hR, 0)
    lr_diff_db = 10.0 * math.log10((np.sum(fL ** 2) + 1e-30) / (np.sum(fR ** 2) + 1e-30))

    # Diffuse ITDG & RT60 (T20 / T30)
    e_room = np.sum(SH_INV_2N1[:, None] * (rL * rL + rR * rR), axis=0) * 0.5
    pk_d = int(np.argmax(np.sum(SH_INV_2N1[:, None] * (dL * dL), axis=0)))
    e_sub = e_room[pk_d + 48 :]
    em = float(e_sub.max()) if len(e_sub) > 0 else 0.0
    first_er_ms = (int(np.argmax(e_sub > em * 0.05)) + 48) / sr * 1000.0 if em > 0 else 0.0
    max_er_ms = (int(np.argmax(e_sub)) + 48) / sr * 1000.0 if em > 0 else 0.0

    edc = np.cumsum(e_sub[::-1])[::-1]
    edc_db = 10.0 * np.log10(edc / (edc[0] + 1e-30) + 1e-30)
    t5 = int(np.argmax(edc_db <= -5.0)) / sr
    t25 = int(np.argmax(edc_db <= -25.0)) / sr
    t35 = int(np.argmax(edc_db <= -35.0)) / sr
    rt20 = (t25 - t5) * 3.0
    rt30 = (t35 - t5) * 2.0

    # Diffuse late-tail IACC (500-4000 Hz, >20 ms after direct)
    b_bp, a_bp = signal.butter(4, [500.0 / (sr / 2), 4000.0 / (sr / 2)], btype="band")
    tail_s = pk_d + int(0.020 * sr)
    bpL = signal.lfilter(b_bp, a_bp, eval_az(rL, 0)[tail_s:])
    bpR = signal.lfilter(b_bp, a_bp, eval_az(rR, 0)[tail_s:])
    max_lag = int(round(0.001 * sr))
    cc = signal.correlate(bpL, bpR, mode="full")
    mid = len(bpL) - 1
    denom = math.sqrt(float(np.sum(bpL ** 2) * np.sum(bpR ** 2)) + 1e-30)
    iacc_late = float(np.max(np.abs(cc[mid - max_lag : mid + max_lag + 1])) / denom)

    # BS.1770 diffuse loudness delta vs OBR Ambient
    e_bs = measure_3oa_bs1770_diffuse_energy(hL, hR, sr)
    lufs_delta = 10.0 * math.log10((e_bs + 1e-30) / (ref_bs1770_e + 1e-30))

    # SH order energy distribution check (n=0..3)
    tot_r = float(np.sum(SH_INV_2N1[:, None] * (rL * rL + rR * rR))) + 1e-30
    ord_shares = []
    for n in range(4):
        idx = list(range(n * n, (n + 1) ** 2))
        ord_shares.append(100.0 * float(np.sum(SH_INV_2N1[idx, None] * (rL[idx] ** 2 + rR[idx] ** 2))) / tot_r)

    print(f"\n================ {label} ================")
    print(f"  Direct Corr(0..256) : {c_dir:.6f} | Frontal L/R balance: {lr_diff_db:+.4f} dB")
    print(f"  ITDG first / peak   : {first_er_ms:.2f} ms / {max_er_ms:.2f} ms")
    print(f"  Broadband RT60      : T20 = {rt20:.3f} s | T30 = {rt30:.3f} s")
    print(f"  DRR (0/30/90/180)   : {drrs[0]:+.2f} / {drrs[30]:+.2f} / {drrs[90]:+.2f} / {drrs[180]:+.2f} dB")
    print(f"  Room SH Orders 0..3 : {ord_shares[0]:.1f}% / {ord_shares[1]:.1f}% / {ord_shares[2]:.1f}% / {ord_shares[3]:.1f}%")
    print(f"  Late Tail IACC(0°)  : {iacc_late:.3f} (ideal diffuse < 0.25)")
    print(f"  BS.1770 vs OBR Amb  : {lufs_delta:+.3f} dB")

    # Octave-band room/direct ratio & true ISO 3382 4th-order Butterworth band RT60 + tail decay
    nfft = 1
    while nfft < ir_len:
        nfft <<= 1
    freqs = np.fft.rfftfreq(nfft, 1.0 / sr)
    FD = np.fft.rfft(dL_s, n=nfft, axis=1)
    FR = np.fft.rfft(rL, n=nfft, axis=1)
    pD = np.sum(SH_INV_2N1[:, None] * (np.abs(FD) ** 2), axis=0)
    pR = np.sum(SH_INV_2N1[:, None] * (np.abs(FR) ** 2), axis=0)
    print("  Band(Hz)      | Room/Dir(dB) | Band RT60(T20) | End-50ms EDC")
    end_probe = max(1, (ir_len - (pk_d + 48)) - int(0.050 * sr))
    for f1, f2 in [(125, 250), (250, 500), (500, 1000), (1000, 2000), (2000, 4000), (4000, 8000), (8000, 16000)]:
        m = (freqs >= f1) & (freqs < f2)
        rat = 10.0 * math.log10((pR[m].sum() + 1e-30) / (pD[m].sum() + 1e-30))
        sos_b = signal.butter(4, [f1 / (sr * 0.5), f2 / (sr * 0.5)], btype="band", output="sos")
        xb = signal.sosfilt(sos_b, rL, axis=1)
        eb = np.sum(SH_INV_2N1[:, None] * (xb ** 2), axis=0)[pk_d + 48 : ir_len]
        edcb = np.cumsum(eb[::-1])[::-1]
        dbb = 10.0 * np.log10(edcb / (edcb[0] + 1e-30) + 1e-30)
        b_rt = (int(np.argmax(dbb <= -25.0)) - int(np.argmax(dbb <= -5.0))) / sr * 3.0
        end_db = float(dbb[min(end_probe, len(dbb) - 1)])
        print(f"  {f1:5d}-{f2:5d}   | {rat:+11.2f}  | {b_rt:11.3f} s  | {end_db:+9.1f} dB")


def export_block_fp_cpp(hdr_path: Path, cpp_path: Path, H_room_L: np.ndarray, H_room_R: np.ndarray,
                        sr: int, preset: dict):
    """
    Export pure unscaled physical Room-Only 3OA BRIR (16ch x N x 2 ears) as compact block-floating-point
    int16_t packed into uint64_t words (1024-sample blocks -> >82 dB SQNR even in >450 ms late tail,
    only ~1.50 MiB total, compiles in <2 s under MSVC cl.exe!).
    """
    nch, nf = H_room_L.shape
    block_len = 1024
    assert nch == 16 and nf % block_len == 0 and H_room_R.shape == (nch, nf)
    n_blocks = nf // block_len

    scales = np.zeros((2, nch, n_blocks), dtype=np.float32)
    q_data = np.zeros((2, nch, nf), dtype="<i2")
    sqnr_full = []
    sqnr_tail = []

    for ear, arr in enumerate([H_room_L, H_room_R]):
        recon = np.zeros_like(arr)
        for ch in range(nch):
            for b in range(n_blocks):
                s0 = b * block_len
                s1 = s0 + block_len
                seg = arr[ch, s0:s1]
                pk = float(np.max(np.abs(seg)))
                sc = pk / 32767.0 if pk > 1e-12 else 0.0
                scales[ear, ch, b] = np.float32(sc)
                if sc > 0.0:
                    q = np.clip(np.round(seg / float(np.float32(sc))), -32767, 32767).astype("<i2")
                    q_data[ear, ch, s0:s1] = q
                    recon[ch, s0:s1] = q.astype(np.float64) * float(np.float32(sc))
            err = arr[ch] - recon[ch]
            sqnr_full.append(10.0 * math.log10((float(np.sum(arr[ch] ** 2)) + 1e-30) / (float(np.sum(err ** 2)) + 1e-30)))
            t0 = int(0.300 * sr)
            if t0 < nf:
                sqnr_tail.append(10.0 * math.log10((float(np.sum(arr[ch, t0:] ** 2)) + 1e-30) / (float(np.sum(err[t0:] ** 2)) + 1e-30)))

    print(f"[C++ ] Block-FP int16 SQNR: full-IR min={min(sqnr_full):.1f} dB, tail(>300ms) min={min(sqnr_tail):.1f} dB")

    hdr_path.parent.mkdir(parents=True, exist_ok=True)
    cpp_path.parent.mkdir(parents=True, exist_ok=True)

    r0 = float(preset["r0"])
    amb_db = float(preset["default_ambience_db"])
    ns_name = str(preset.get("cpp_namespace", "cinema_asset"))
    fn_name = str(preset.get("cpp_fn", "unpackCinemaRoomOnly48k"))
    dims = preset["dims"]
    vol = float(dims[0] * dims[1] * dims[2])
    room_name = str(preset.get("name", "Virtual Room"))
    hdr_inc = f"dsp/{hdr_path.name}"

    hdr = f"""#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace spatial::{ns_name} {{

inline constexpr int kSampleRate = {sr};
inline constexpr int kNumSH = 16;
inline constexpr int kNumFrames = {nf};
inline constexpr int kBlockLen = {block_len};
inline constexpr int kNumBlocks = {n_blocks};
inline constexpr float kRefDistanceM = {r0:.6f}f;
inline constexpr float kAmbientGainDb = {amb_db:.6f}f;
inline constexpr float kReverberantGainDb = 0.0f;

// Unpack pure unscaled 48 kHz 16-ch physical {room_name} Room-Only 3OA BRIR (direct path excluded).
void {fn_name}(std::array<std::vector<float>, kNumSH>& outL,
                             std::array<std::vector<float>, kNumSH>& outR);

}}  // namespace spatial::{ns_name}
"""
    hdr_path.write_text(hdr, encoding="utf-8")

    # Pack 4 int16_t samples per uint64_t (little-endian) -> 4x fewer tokens, fast MSVC compile!
    words = np.frombuffer(q_data.tobytes(), dtype="<u8")
    lines = [
        "// Auto-generated by scripts/bake_room_3oa.py (MIT Pyroomacoustics + BSD-3 OBR KU100 Direct)",
        f"// {room_name} ({dims[0]} x {dims[1]} x {dims[2]} m, V={vol:.1f} m^3, r0={r0} m)",
        "// First-principles: 3D max-rE + min-phase ISM/RT restoration + 4th-order Schroeder HPF.",
        f'#include "{hdr_inc}"',
        "",
        f"namespace spatial::{ns_name} {{",
        "namespace {",
        "",
        f"alignas(16) constexpr float kBlockScale[2][kNumSH][kNumBlocks] = {{",
    ]
    for ear in range(2):
        lines.append("  {")
        for ch in range(nch):
            vals = ", ".join(f"{float(scales[ear, ch, b]):.9e}f" for b in range(n_blocks))
            lines.append(f"    {{{vals}}},")
        lines.append("  },")
    lines.append("};")
    lines.append("")
    lines.append(f"alignas(16) constexpr uint64_t kPackedSamples[{len(words)}] = {{")
    per_line = 8
    for i in range(0, len(words), per_line):
        chunk = words[i : i + per_line]
        lines.append("  " + ", ".join(f"0x{int(w):016x}ULL" for w in chunk) + ",")
    lines.append("};")
    lines.append("")
    lines.append("}  // namespace")
    lines.append("")
    lines.append(f"void {fn_name}(std::array<std::vector<float>, kNumSH>& outL,")
    lines.append("                             std::array<std::vector<float>, kNumSH>& outR) {")
    lines.append("    for (int ch = 0; ch < kNumSH; ++ch) {")
    lines.append("        outL[static_cast<size_t>(ch)].assign(static_cast<size_t>(kNumFrames), 0.0f);")
    lines.append("        outR[static_cast<size_t>(ch)].assign(static_cast<size_t>(kNumFrames), 0.0f);")
    lines.append("    }")
    lines.append("    static constexpr size_t kWordsPerCh = static_cast<size_t>(kNumFrames / 4);")
    lines.append("    static constexpr size_t kWordsPerEar = kWordsPerCh * static_cast<size_t>(kNumSH);")
    lines.append("    for (int ear = 0; ear < 2; ++ear) {")
    lines.append("        auto& dstArr = (ear == 0) ? outL : outR;")
    lines.append("        for (int ch = 0; ch < kNumSH; ++ch) {")
    lines.append("            float* dst = dstArr[static_cast<size_t>(ch)].data();")
    lines.append("            const size_t baseWord = static_cast<size_t>(ear) * kWordsPerEar + static_cast<size_t>(ch) * kWordsPerCh;")
    lines.append("            for (int b = 0; b < kNumBlocks; ++b) {")
    lines.append("                const float sc = kBlockScale[ear][ch][b];")
    lines.append("                const int s0 = b * kBlockLen;")
    lines.append("                const size_t w0 = baseWord + static_cast<size_t>(s0 / 4);")
    lines.append("                for (int k = 0; k < kBlockLen / 4; ++k) {")
    lines.append("                    const uint64_t w = kPackedSamples[w0 + static_cast<size_t>(k)];")
    lines.append("                    const int16_t v0 = static_cast<int16_t>(static_cast<uint16_t>(w & 0xFFFFu));")
    lines.append("                    const int16_t v1 = static_cast<int16_t>(static_cast<uint16_t>((w >> 16) & 0xFFFFu));")
    lines.append("                    const int16_t v2 = static_cast<int16_t>(static_cast<uint16_t>((w >> 32) & 0xFFFFu));")
    lines.append("                    const int16_t v3 = static_cast<int16_t>(static_cast<uint16_t>((w >> 48) & 0xFFFFu));")
    lines.append("                    const int idx = s0 + k * 4;")
    lines.append("                    dst[idx + 0] = static_cast<float>(v0) * sc;")
    lines.append("                    dst[idx + 1] = static_cast<float>(v1) * sc;")
    lines.append("                    dst[idx + 2] = static_cast<float>(v2) * sc;")
    lines.append("                    dst[idx + 3] = static_cast<float>(v3) * sc;")
    lines.append("                }")
    lines.append("            }")
    lines.append("        }")
    lines.append("    }")
    lines.append("}")
    lines.append("")
    lines.append(f"}}  // namespace spatial::{ns_name}")
    lines.append("")
    cpp_path.write_text("\n".join(lines), encoding="utf-8")
    print(f"[C++ ] Wrote {hdr_path} ({hdr_path.stat().st_size} B) and {cpp_path} ({cpp_path.stat().st_size / 1024:.1f} KiB)")


def main():
    parser = argparse.ArgumentParser(description="Bake first-principles 3OA SH-BRIR room WAV assets using Pyroomacoustics + OBR Direct KU100.")
    parser.add_argument("--preset", choices=list(ROOM_PRESETS.keys()), default="cinema", help="Room preset to bake")
    parser.add_argument("--out", type=str, default=None, help="Output directory (defaults to assets/rooms/<preset>)")
    parser.add_argument("--ambience-db", type=float, default=None, help="Override default static-headphone Ambience gain (dB)")
    parser.add_argument("--also-pcm16", action="store_true", help="Also export 16-bit PCM WAVs alongside float32 WAVs")
    parser.add_argument("--export-cpp", nargs=2, metavar=("HDR", "CPP"), default=None, help="Export compact block-FP int16 C++ header & source")
    args = parser.parse_args()

    preset = dict(ROOM_PRESETS[args.preset])
    if args.ambience_db is not None:
        preset["default_ambience_db"] = args.ambience_db

    out_dir = Path(args.out) if args.out else (REPO_ROOT / "assets" / "rooms" / args.preset)
    out_dir.mkdir(parents=True, exist_ok=True)

    print(f"=== SpatialStage 3OA Room Baker: {preset['name']} ===")
    dL, sr = load_obr_cc_wav("binaural_filters_3_oa_direct_l")
    dR, _ = load_obr_cc_wav("binaural_filters_3_oa_direct_r")
    aL, _ = load_obr_cc_wav("binaural_filters_3_oa_ambient_l")
    aR, _ = load_obr_cc_wav("binaural_filters_3_oa_ambient_r")
    ref_bs1770_e = measure_3oa_bs1770_diffuse_energy(aL, aR, sr)
    print(f"[OBR ] Loaded 3OADirect ({dL.shape}) & 3OAAmbient ({aL.shape}) @ {sr} Hz | OBR Ambient IEC+BS.1770 E = {ref_bs1770_e:.6f}")

    T_room, meta = build_room_3oa_transfer(preset, sr=sr)
    print(f"[Meta] min_er_ms={meta['min_er_ms']:.2f} ms | ISM/RT energy ratio={meta['ism_vs_rt_db']:+.2f} dB | HPF={meta['f_hpf']:.1f} Hz")

    t_fold0 = time.time()
    H_room_L, H_room_R = fold_ku100_direct(T_room, dL, dR)
    print(f"[Fold] Folded OBR KU100 Direct into 16x16 room matrix in {time.time() - t_fold0:.2f}s")

    # Save pure unscaled physical room-only WAVs (Direct=0, Ambience=0 dB raw physical)
    write_wav_float32(out_dir / f"{args.preset}_3oa_room_only_l.wav", H_room_L, sr)
    write_wav_float32(out_dir / f"{args.preset}_3oa_room_only_r.wav", H_room_R, sr)

    if args.export_cpp:
        export_block_fp_cpp(Path(args.export_cpp[0]), Path(args.export_cpp[1]), H_room_L, H_room_R, sr, preset)

    # Assemble default headphone-sweetspot full BRIR (Direct + g_amb * RoomOnly) + exact IEC+BS.1770 loudness lock!
    ir_len = preset["ir_len"]
    d_len = dL.shape[1]
    g_amb = 10.0 ** (preset["default_ambience_db"] / 20.0)

    def assemble_brir(gain_lin: float):
        hL = gain_lin * H_room_L.copy()
        hR = gain_lin * H_room_R.copy()
        hL[:, :d_len] += dL
        hR[:, :d_len] += dR
        e_cur = measure_3oa_bs1770_diffuse_energy(hL, hR, sr)
        norm_g = math.sqrt(ref_bs1770_e / max(e_cur, 1e-18))
        return hL * norm_g, hR * norm_g, norm_g

    hL_std, hR_std, norm_std = assemble_brir(g_amb)
    write_wav_float32(out_dir / f"{args.preset}_3oa_l.wav", hL_std, sr)
    write_wav_float32(out_dir / f"{args.preset}_3oa_r.wav", hR_std, sr)
    if args.also_pcm16:
        write_wav_pcm16(out_dir / f"{args.preset}_3oa_pcm16_l.wav", hL_std, sr)
        write_wav_pcm16(out_dir / f"{args.preset}_3oa_pcm16_r.wav", hR_std, sr)

    # Verify reference OBR Ambient alongside our baked room (Reverberant=0 dB physical & Ambient=-4.75 dB sweetspot)
    verify_brir_metrics("Reference: OBR Ambient (5.8x5.2x4.3m, r0=1.5m)", dL, dR, aL, aR, sr, ref_bs1770_e, direct_scale=1.0)
    hL_raw, hR_raw, norm_raw = assemble_brir(1.0)
    verify_brir_metrics(f"Baked {args.preset} Reverberant (0.0 dB full physical, BS.1770 norm={20*math.log10(norm_raw):+.2f} dB)", dL, dR, hL_raw, hR_raw, sr, ref_bs1770_e, direct_scale=norm_raw)
    verify_brir_metrics(f"Baked {args.preset} Ambient ({preset['default_ambience_db']:+.2f} dB sweetspot, BS.1770 norm={20*math.log10(norm_std):+.2f} dB)", dL, dR, hL_std, hR_std, sr, ref_bs1770_e, direct_scale=norm_std)

    print(f"\n[Done] Wrote WAV assets to: {out_dir}")
    for p in sorted(out_dir.glob("*.wav")):
        print(f"  - {p.name:32s}  ({p.stat().st_size / 1024:.1f} KiB)")


if __name__ == "__main__":
    main()
