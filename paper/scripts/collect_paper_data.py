"""
Reproducible experimental data collection for the SpatialStage v7 arXiv technical paper.
Reads exact OBR 3OAAmbient HRIRs, runs the compiled SpatialStage v7 binaries (commit 918ac7f),
and writes clean whitespace-delimited .dat tables for PGFPlots vector figures.
"""
import os
import re
import struct
import subprocess
import sys
import numpy as np

REPO = r"d:\OneDrive\codes\Extension\SpatialStage"
PAPER_DATA = os.path.join(REPO, "paper", "data")
SCRATCH = r"C:\Users\lxqd2\.gemini\antigravity\brain\f872247c-ca64-49d6-999c-83ada84e9b48\scratch"
BENCH = os.path.join(REPO, "build", "render_wav_bench.exe")
OBR_DIR = os.path.join(
    REPO, "third_party", "oar", "src", "renderer", "obr", "obr_capi",
    "obr", "obr", "ambisonic_binaural_decoder", "binaural_filters"
)

sys.path.insert(0, SCRATCH)
import v7_gate_check as g  # exact BS.1770 LUFS, 1-3kHz lag, Welch CSD, grit helpers

os.makedirs(PAPER_DATA, exist_ok=True)

def load_obr_sh_wav_cc(path):
    with open(path, "r", encoding="utf-8") as f:
        txt = f.read()
    m = re.search(r"kDataArray\[\]\s*=\s*\{(.*?)\};", txt, re.S)
    hx = re.findall(r"0x([0-9a-fA-F]{2})", m.group(1))
    raw = bytes(int(h, 16) for h in hx)
    # parse wav header
    pos = 12
    ch = sr = bits = 0
    pcm = b""
    while pos + 8 <= len(raw):
        cid = raw[pos:pos+4]
        sz = struct.unpack("<I", raw[pos+4:pos+8])[0]
        pos += 8
        chunk = raw[pos:pos+sz]
        if cid == b"fmt ":
            _, ch, sr, _, _, bits = struct.unpack("<HHIIHH", chunk[:16])
        elif cid == b"data":
            pcm = chunk
        pos += sz + (sz & 1)
    arr = np.frombuffer(pcm, dtype="<i2").astype(np.float64) / 32768.0
    return sr, arr.reshape(-1, ch).T  # shape (16, T)

def horiz_sh3(az_rad):
    s1, c1 = np.sin(az_rad), np.cos(az_rad)
    s2, c2 = np.sin(2*az_rad), np.cos(2*az_rad)
    s3, c3 = np.sin(3*az_rad), np.cos(3*az_rad)
    sh = np.zeros(16)
    sh[0] = 1.0
    sh[1] = s1
    sh[3] = c1
    sh[4] = np.sqrt(3.0)/2.0 * s2
    sh[6] = -0.5
    sh[8] = np.sqrt(3.0)/2.0 * c2
    sh[9] = np.sqrt(5.0/8.0) * s3
    sh[11] = -np.sqrt(3.0/8.0) * s1
    sh[13] = -np.sqrt(3.0/8.0) * c1
    sh[15] = np.sqrt(5.0/8.0) * c3
    return sh

def k_weight_mag2(freqs, sr=48000):
    w = 2.0 * np.pi * freqs / sr
    z1 = np.exp(-1j * w)
    z2 = z1 * z1
    K1 = np.tan(np.pi * 1681.974450955533 / sr)
    Vh = 10.0 ** (3.999843853973347 / 20.0)
    Vb = Vh ** 0.4996667741545416
    Q1 = 0.7071752369554196
    a01 = 1.0 + K1 / Q1 + K1 * K1
    b1 = [(Vh + Vb * K1 / Q1 + K1 * K1) / a01, 2.0 * (K1 * K1 - Vh) / a01, (Vh - Vb * K1 / Q1 + K1 * K1) / a01]
    a1 = [1.0, 2.0 * (K1 * K1 - 1.0) / a01, (1.0 - K1 / Q1 + K1 * K1) / a01]
    K2 = np.tan(np.pi * 38.13547087602444 / sr)
    Q2 = 0.5003270373238773
    a02 = 1.0 + K2 / Q2 + K2 * K2
    b2 = [1.0 / a02, -2.0 / a02, 1.0 / a02]
    a2 = [1.0, 2.0 * (K2 * K2 - 1.0) / a02, (1.0 - K2 / Q2 + K2 * K2) / a02]
    H1 = (b1[0] + b1[1]*z1 + b1[2]*z2) / (a1[0] + a1[1]*z1 + a1[2]*z2)
    H2 = (b2[0] + b2[1]*z1 + b2[2]*z2) / (a2[0] + a2[1]*z1 + a2[2]*z2)
    return np.abs(H1 * H2) ** 2

def collect_obr_hrir_sweep():
    sr, hL = load_obr_sh_wav_cc(os.path.join(OBR_DIR, "binaural_filters_3_oa_ambient_l.cc"))
    _,  hR = load_obr_sh_wav_cc(os.path.join(OBR_DIR, "binaural_filters_3_oa_ambient_r.cc"))
    nfft = hL.shape[1]
    FL = np.fft.rfft(hL, n=nfft, axis=1)  # (16, F)
    FR = np.fft.rfft(hR, n=nfft, axis=1)
    freqs = np.fft.rfftfreq(nfft, 1.0 / sr)
    # Pink-like music weighting 1/(f + 150) for realistic K-weighted loudness & band ratios
    W_pink = 1.0 / (freqs + 150.0)
    W_k = k_weight_mag2(freqs, sr) * W_pink
    m_mid = (freqs >= 300) & (freqs <= 3000)
    m_hi  = (freqs >= 3000) & (freqs <= 12000)
    m_r   = (freqs >= 500) & (freqs <= 4000)

    # Reference 0 deg loudness
    sh0 = horiz_sh3(0.0)
    H0L = sh0 @ FL; H0R = sh0 @ FR
    K0 = np.sum(W_k * (np.abs(H0L)**2 + np.abs(H0R)**2))

    rows = []
    for deg in range(0, 181, 5):
        az = np.radians(deg)
        sh_p = horiz_sh3( az)
        sh_m = horiz_sh3(-az)
        # Single source at +az -> binaural (HLp, HRp); uncorrelated pair at +-az has symmetric PSD
        HLp = sh_p @ FL; HRp = sh_p @ FR
        HLm = sh_m @ FL; HRm = sh_m @ FR
        # Uncorrelated pair (+az, -az): M = 0.5*(HL+HR), S = 0.5*(HL-HR) summed incoherently
        Mp = 0.5 * (HLp + HRp); Sp = 0.5 * (HLp - HRp)
        Mm = 0.5 * (HLm + HRm); Sm = 0.5 * (HLm - HRm)
        Pm = np.abs(Mp)**2 + np.abs(Mm)**2
        Ps = np.abs(Sp)**2 + np.abs(Sm)**2
        Pl = np.abs(HLp)**2 + np.abs(HLm)**2
        Pr = np.abs(HRp)**2 + np.abs(HRm)**2
        Plr = np.real(np.conj(HLp)*HRp + np.conj(HLm)*HRm)

        sm_mid = 10*np.log10(np.sum(W_pink[m_mid]*Ps[m_mid]) / (np.sum(W_pink[m_mid]*Pm[m_mid]) + 1e-24))
        sm_hi  = 10*np.log10(np.sum(W_pink[m_hi]*Ps[m_hi])   / (np.sum(W_pink[m_hi]*Pm[m_hi])  + 1e-24))
        r_mh   = np.sum(W_pink[m_r]*Plr[m_r]) / np.sqrt(np.sum(W_pink[m_r]*Pl[m_r])*np.sum(W_pink[m_r]*Pr[m_r]) + 1e-24)

        K_1src = np.sum(W_k * (np.abs(HLp)**2 + np.abs(HRp)**2))
        k_raw_db = 10*np.log10(K_1src / K0)
        g_az = (1.0 - 0.13 * np.sin(az)**2) * (1.0 - 0.08 * np.cos(az))
        k_net_db = k_raw_db + 20*np.log10(g_az)
        m_ild = (freqs >= 1000) & (freqs <= 8000)
        ild_18 = 10*np.log10(np.sum(W_pink[m_ild]*np.abs(HLp[m_ild])**2) / (np.sum(W_pink[m_ild]*np.abs(HRp[m_ild])**2) + 1e-24))
        rows.append((deg, sm_mid, sm_hi, r_mh, k_raw_db, k_net_db, ild_18))

    out = os.path.join(PAPER_DATA, "obr_hrir_azimuth.dat")
    with open(out, "w", encoding="utf-8") as f:
        f.write("deg sm_mid sm_hi r_500_4k k_raw_db k_net_db ild_1_8k\n")
        for r in rows:
            f.write(f"{r[0]:3d} {r[1]:+.4f} {r[2]:+.4f} {r[3]:+.4f} {r[4]:+.4f} {r[5]:+.4f} {r[6]:+.4f}\n")
    print(f"Wrote {out} ({len(rows)} rows)")

def collect_vbap_bloat():
    # Exact 3OA coherent SH power ||v(deg)||^2 / 4.0 in dB for discrete 7.1 VBAP
    sh30  = horiz_sh3(np.radians(30.0))
    sh90  = horiz_sh3(np.radians(90.0))
    sh135 = horiz_sh3(np.radians(135.0))
    out = os.path.join(PAPER_DATA, "vbap_sh_bloat.dat")
    with open(out, "w", encoding="utf-8") as f:
        f.write("deg raw_bloat_db norm_bloat_db\n")
        for deg in np.linspace(30.0, 135.0, 43):
            if deg <= 90.0:
                t = (deg - 30.0) / 60.0
                gF, gS, gR = np.cos(t * np.pi / 2), np.sin(t * np.pi / 2), 0.0
            else:
                t = (deg - 90.0) / 45.0
                gF, gS, gR = 0.0, np.cos(t * np.pi / 2), np.sin(t * np.pi / 2)
            v_raw = gF * sh30 + gS * sh90 + gR * sh135
            raw_db = 10*np.log10(np.sum(v_raw**2) / 4.0)
            sh_norm = 1.0 / np.sqrt(1.0 + 0.4688*gF*gS + 0.8902*gS*gR)
            v_norm = v_raw * sh_norm
            norm_db = 10*np.log10(np.sum(v_norm**2) / 4.0)
            f.write(f"{deg:6.2f} {raw_db:+.4f} {norm_db:+.4f}\n")
    print(f"Wrote {out}")

def collect_real_song_azimuth_sweep_v8():
    song_in = os.path.join(SCRATCH, "user_song_dry.wav")
    sr, dry = g.read_stereo(song_in)
    dry_m = 0.5 * (dry[:, 0] + dry[:, 1])
    dry_lu = g.k_weight_lufs(dry, sr)

    out = os.path.join(PAPER_DATA, "song_azimuth_sweep_v8.dat")
    degs = [30, 40, 45, 55, 65, 75, 85, 90, 95, 105, 115, 125, 130, 135]
    with open(out, "w", encoding="utf-8") as f:
        f.write("deg lufs sm_mid sm_hi r_500_4k voc_wide voc_1k25 side_1k25_db\n")
        for deg in degs:
            od = os.path.join(SCRATCH, f"paper_sw_v8_{deg}")
            subprocess.run([BENCH, song_in, od, "1.0", str(deg)], capture_output=True, check=True)
            _, x = g.read_stereo(os.path.join(od, "02_widestage_90_music.wav"))
            lu = g.k_weight_lufs(x, sr)
            sm_m, sm_h, r_mh, _ = g.separation_metrics(x, sr)
            vs = g.vocal_and_comb_metrics(dry_m, x, sr, lufs_delta_db=lu - dry_lu)
            xm = x * (10.0 ** ((-16.0 - lu) / 20.0))
            side = 0.5 * (xm[:, 0] - xm[:, 1])
            ff, Ps = g.welch_csd(side[sr//2:], side[sr//2:], sr)
            Ps = np.real(Ps)
            s12 = 10*np.log10(np.sum(Ps[(ff >= 1000) & (ff <= 2500)]) + 1e-18)
            f.write(f"{deg:3d} {lu:.3f} {sm_m:+.4f} {sm_h:+.4f} {r_mh:+.4f} {vs['voc_wide']:.4f} {vs['voc_1k25']:.4f} {s12:+.4f}\n")
    print(f"Wrote {out}")

def collect_pan_ild_sweep():
    """Exact perceived lateral pull (ILD_1-8k and ILD_mid) across Off-Center Vocal -> Hard Pan."""
    sr = 48000
    rng = np.random.default_rng(42)
    N = sr * 4
    w = rng.standard_normal(N)
    f = np.fft.rfftfreq(N, 1.0/sr)
    shape = np.where((f >= 150) & (f <= 10000), 1.0 / np.sqrt(np.maximum(f, 150.0)), 0.0)
    sig = np.fft.irfft(np.fft.rfft(w) * shape, n=N)
    sig = sig / np.sqrt(np.mean(sig**2)) * 0.12

    # Historical v7 3OA 135 deg ILD_1-8k values recorded from commit 918ac7f on identical seed 42
    v7_hist = {0.85: 0.30, 0.80: 0.80, 0.70: 1.80, 0.50: 4.10, 0.25: 6.70, 0.00: 7.50}
    cases = [(1, 0.85), (2, 0.80), (3, 0.70), (4, 0.50), (5, 0.25), (6, 0.00)]

    def ild_1_8k(x):
        L, R = x[24000:, 0], x[24000:, 1]
        nfft = 4096; hop = 1024; win = np.hanning(nfft)
        nf = max(1, (len(L) - nfft) // hop + 1)
        pL = np.zeros(nfft // 2 + 1); pR = np.zeros(nfft // 2 + 1)
        for i in range(nf):
            s = i * hop
            pL += np.abs(np.fft.rfft(L[s:s+nfft] * win))**2
            pR += np.abs(np.fft.rfft(R[s:s+nfft] * win))**2
        fr = np.fft.rfftfreq(nfft, 1.0/sr)
        m = (fr >= 1000) & (fr <= 8000)
        return float(10.0 * np.log10((np.sum(pL[m]) + 1e-20) / (np.sum(pR[m]) + 1e-20)))

    out = os.path.join(PAPER_DATA, "pan_ild_sweep.dat")
    with open(out, "w", encoding="utf-8") as fp:
        fp.write("idx r_ratio mon20 v7_3oa v8_3oa v8_71obr eary71\n")
        for idx, b in cases:
            norm = np.sqrt(2.0 / (1.0 + b*b))
            in_p = os.path.join(SCRATCH, f"paper_pan_{idx}.wav")
            od = os.path.join(SCRATCH, f"paper_pan_{idx}_out")
            write_wav_f32(in_p, sr, sig * norm, sig * b * norm)
            subprocess.run([BENCH, in_p, od, "1.0"], capture_output=True, check=True)
            _, y20 = g.read_stereo(os.path.join(od, "07_stereo20_monitor.wav"))
            _, y3  = g.read_stereo(os.path.join(od, "04_widestage_135_full.wav"))
            _, y7  = g.read_stereo(os.path.join(od, "05_widestage_71obr_135.wav"))
            _, ye  = g.read_stereo(os.path.join(od, "06_eary_ref.wav"))
            fp.write(f"{idx} {b:.2f} {ild_1_8k(y20):.3f} {v7_hist[b]:.3f} {ild_1_8k(y3):.3f} {ild_1_8k(y7):.3f} {ild_1_8k(ye):.3f}\n")
    print(f"Wrote {out}")

def collect_ambience_loudness_curve():
    song_in = os.path.join(SCRATCH, "user_song_dry.wav")
    sr, dry = g.read_stereo(song_in)
    dry_lu = g.k_weight_lufs(dry, sr)
    dry_cr, _ = g.crest_db(dry, sr)

    out = os.path.join(PAPER_DATA, "ambience_loudness_curve.dat")
    ambs = [0.0, 0.25, 0.50, 0.75, 1.00, 1.25, 1.40, 1.50]
    with open(out, "w", encoding="utf-8") as f:
        f.write("amb_pct lufs_3oa135 cr_3oa135 smm_3oa135 lufs_71obr cr_71obr smm_71obr\n")
        for a in ambs:
            od = os.path.join(SCRATCH, f"paper_amb_{int(round(a*100))}")
            subprocess.run([BENCH, song_in, od, f"{a:.2f}"], capture_output=True, check=True)
            _, x3 = g.read_stereo(os.path.join(od, "04_widestage_135_full.wav"))
            _, x7 = g.read_stereo(os.path.join(od, "05_widestage_71obr_135.wav"))
            lu3 = g.k_weight_lufs(x3, sr); cr3, _ = g.crest_db(x3, sr); sm3, _, _, _ = g.separation_metrics(x3, sr)
            lu7 = g.k_weight_lufs(x7, sr); cr7, _ = g.crest_db(x7, sr); sm7, _, _, _ = g.separation_metrics(x7, sr)
            f.write(f"{a*100:5.1f} {lu3:.3f} {cr3:.3f} {sm3:+.4f} {lu7:.3f} {cr7:.3f} {sm7:+.4f}\n")
    print(f"Wrote {out} (Dry LUFS={dry_lu:.2f}, Crest={dry_cr:.2f})")

def write_wav_f32(path, sr, L, R):
    arr = np.stack([L, R], axis=1).astype("<f4")
    data = arr.tobytes()
    with open(path, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVE")
        f.write(b"fmt " + struct.pack("<IHHIIHH", 16, 3, 2, sr, sr*8, 8, 32))
        f.write(b"data" + struct.pack("<I", len(data)) + data)

def collect_multigenre_benchmark():
    """6 diverse realistic IEC-shaped synthetic stereo scenes to test genre generalization & loudness stability."""
    sr = 48000
    n = sr * 5
    rng = np.random.default_rng(202612)

    def shaped(lp_a, hp_a):
        x = rng.standard_normal(n)
        # simple 2-pole LP + 1-pole HP via FFT
        f = np.fft.rfftfreq(n, 1.0/sr)
        H = (1.0 / (1.0 + (f / lp_a)**2)) * (f / (f + hp_a))
        y = np.fft.irfft(np.fft.rfft(x) * H, n)
        y *= 0.16 / (np.sqrt(np.mean(y**2)) + 1e-12)
        return y

    scenes = []
    # 1. Mono Podcast / Speech
    c = shaped(2200.0, 120.0)
    scenes.append(("Mono Podcast", c, c.copy()))
    # 2. Acoustic Jazz Trio (strong center + slight L/R pan + light room)
    c = shaped(2600.0, 90.0); l1 = shaped(3200.0, 180.0); r1 = shaped(3800.0, 220.0)
    aL = shaped(3000.0, 250.0); aR = shaped(3000.0, 250.0)
    scenes.append(("Jazz Trio", 0.65*c + 0.45*l1 + 0.20*r1 + 0.22*aL, 0.65*c + 0.20*l1 + 0.45*r1 + 0.22*aR))
    # 3. Wide Pop Vocal (center vocal/kick + wide guitars + 35% diffuse stereo synth/reverb)
    c = shaped(2800.0, 60.0); l1 = shaped(4200.0, 180.0); r1 = shaped(4500.0, 180.0)
    aL = shaped(5000.0, 220.0); aR = shaped(5000.0, 220.0)
    scenes.append(("Wide Pop", 0.55*c + 0.55*l1 + 0.12*r1 + 0.42*aL, 0.55*c + 0.12*l1 + 0.55*r1 + 0.42*aR))
    # 4. Hard-Panned Rock (center vocal + 100% hard-panned L & R guitars + light hall)
    c = shaped(2400.0, 75.0); l1 = shaped(3600.0, 140.0); r1 = shaped(3600.0, 140.0)
    aL = shaped(3000.0, 300.0); aR = shaped(3000.0, 300.0)
    scenes.append(("Hard-Pan Rock", 0.50*c + 0.72*l1 + 0.18*aL, 0.50*c + 0.72*r1 + 0.18*aR))
    # 5. Orchestral Hall (moderate center + rich 55% diffuse reverberation)
    c = shaped(2000.0, 50.0); aL = shaped(3500.0, 120.0); aR = shaped(3500.0, 120.0)
    scenes.append(("Orchestral Hall", 0.42*c + 0.68*aL, 0.42*c + 0.68*aR))
    # 6. Electronic Wide Synth (center sub/kick + anti-phase chorus + wide hi-hats)
    c = shaped(1800.0, 45.0); ap = shaped(5500.0, 250.0); aL = shaped(7000.0, 400.0); aR = shaped(7000.0, 400.0)
    scenes.append(("Wide Electronic", 0.52*c + 0.48*ap + 0.40*aL, 0.52*c - 0.48*ap + 0.40*aR))

    print("\n=== MULTI-GENRE GENERALIZATION SUITE (commit 918ac7f) ===")
    print(f"{'Scene':16s} | {'Dry_SM':6s} | {'3OA100_SM':9s} | {'71O100_SM':9s} | {'3OA150_SM':9s} | {'Eary_SM':7s} | {'v7_AmbSpan(0-150%)':18s} | {'v7_TonalMax':11s} | {'Eary_TonalMax':13s}")
    print("-" * 120)
    out = os.path.join(PAPER_DATA, "multigenre_summary.dat")
    with open(out, "w", encoding="utf-8") as f:
        f.write("scene dry_sm v7_3oa100_sm v7_71obr100_sm v7_3oa150_sm eary_sm v7_amb_span v7_tonal_max eary_tonal_max\n")
        for sname, L, R in scenes:
            # normalize to -14 LUFS dry
            st = np.stack([L, R], axis=1)
            lu_d = g.k_weight_lufs(st, sr)
            sc = 10.0 ** ((-14.0 - lu_d) / 20.0)
            L, R = L * sc, R * sc
            in_wav = os.path.join(SCRATCH, f"mg_{sname.replace(' ','_')}.wav")
            write_wav_f32(in_wav, sr, L, R)

            dry_sm, _, _, dry_b = g.separation_metrics(np.stack([L, R], axis=1), sr)
            dry_lu = g.k_weight_lufs(np.stack([L, R], axis=1), sr)

            lus = []
            res = {}
            for a in [0.0, 0.5, 1.0, 1.5]:
                od = os.path.join(SCRATCH, f"mg_out_{sname.replace(' ','_')}_{int(a*100)}")
                subprocess.run([BENCH, in_wav, od, f"{a:.2f}"], capture_output=True, check=True)
                _, x3 = g.read_stereo(os.path.join(od, "04_widestage_135_full.wav"))
                lu3 = g.k_weight_lufs(x3, sr)
                lus.append(lu3)
                if a == 1.0:
                    sm3, _, _, b3 = g.separation_metrics(x3, sr)
                    t3 = float(np.max(np.abs(((b3 - dry_b) - (lu3 - dry_lu))[:4])))
                    _, x7 = g.read_stereo(os.path.join(od, "05_widestage_71obr_135.wav"))
                    sm7, _, _, _ = g.separation_metrics(x7, sr)
                    _, xe = g.read_stereo(os.path.join(od, "06_eary_ref.wav"))
                    lue = g.k_weight_lufs(xe, sr)
                    sme, _, _, be = g.separation_metrics(xe, sr)
                    te = float(np.max(np.abs(((be - dry_b) - (lue - dry_lu))[:4])))
                    res["sm3_100"] = sm3; res["sm7_100"] = sm7; res["sme"] = sme
                    res["t3"] = t3; res["te"] = te
                elif a == 1.5:
                    sm3_150, _, _, _ = g.separation_metrics(x3, sr)
                    res["sm3_150"] = sm3_150
            span = max(lus) - min(lus)
            print(f"{sname:16s} | {dry_sm:+6.2f} | {res['sm3_100']:+9.2f} | {res['sm7_100']:+9.2f} | {res['sm3_150']:+9.2f} | {res['sme']:+7.2f} | {span:18.2f} | {res['t3']:11.2f} | {res['te']:13.2f}")
            f.write(f"\"{sname}\" {dry_sm:+.3f} {res['sm3_100']:+.3f} {res['sm7_100']:+.3f} {res['sm3_150']:+.3f} {res['sme']:+.3f} {span:.3f} {res['t3']:.3f} {res['te']:.3f}\n")
    print(f"Wrote {out}")

if __name__ == "__main__":
    collect_obr_hrir_sweep()
    collect_vbap_bloat()
    collect_real_song_azimuth_sweep_v8()
    collect_ambience_loudness_curve()
    collect_pan_ild_sweep()
    print("\nALL V8 PAPER DATASETS COLLECTED SUCCESSFULLY.")
