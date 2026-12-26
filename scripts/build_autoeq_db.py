#!/usr/bin/env python3
"""
Build SpatialStage's compact embedded offline AutoEq binary database (assets/autoeq_db.bin)
from an upstream jaakkopasanen/AutoEq checkout (reads straight from git objects via
`git ls-tree` + `git cat-file --batch` so Windows MAX_PATH never truncates long earpad names!).

Usage:
    python scripts/build_autoeq_db.py --repo <path_to_autoeq_git_repo> --out assets/autoeq_db.bin
"""

from __future__ import annotations

import argparse
import math
import os
import re
import struct
import subprocess
import sys
import urllib.parse
import zlib
from collections import defaultdict
from pathlib import Path
from typing import Dict, List, Optional, Tuple


MAGIC = b"SSAEQDB1"
FORMAT_VERSION = 1
FLAG_LZ4_RAW = 1


# ---------------------------------------------------------------------------
# Pure-Python LZ4 raw block compressor (compatible with standard LZ4 block
# format; paired with a tiny ~45-line bounds-checked pure-C++ decompressor).
# ---------------------------------------------------------------------------
def lz4_compress_block(src: bytes) -> bytes:
    n = len(src)
    if n == 0:
        return b""

    hash_log = 15
    hash_size = 1 << hash_log
    hash_table = [-1] * hash_size
    out = bytearray()

    anchor = 0
    pos = 0
    mf_limit = n - 12
    match_limit = n - 5

    def write_len(extra: int) -> None:
        while extra >= 255:
            out.append(255)
            extra -= 255
        out.append(extra)

    while pos < mf_limit:
        seq = int.from_bytes(src[pos : pos + 4], "little")
        h = ((seq * 2654435761) & 0xFFFFFFFF) >> (32 - hash_log)
        ref = hash_table[h]
        hash_table[h] = pos

        if (
            ref >= 0
            and (pos - ref) <= 65535
            and src[ref : ref + 4] == src[pos : pos + 4]
        ):
            # Extend match length
            m_len = 4
            max_m = match_limit - pos
            while m_len < max_m and src[ref + m_len] == src[pos + m_len]:
                m_len += 1

            lit_len = pos - anchor
            tok_lit = 15 if lit_len >= 15 else lit_len
            tok_mat = 15 if (m_len - 4) >= 15 else (m_len - 4)
            out.append((tok_lit << 4) | tok_mat)
            if lit_len >= 15:
                write_len(lit_len - 15)
            if lit_len > 0:
                out.extend(src[anchor:pos])

            offset = pos - ref
            out.append(offset & 0xFF)
            out.append((offset >> 8) & 0xFF)

            if (m_len - 4) >= 15:
                write_len((m_len - 4) - 15)

            pos += m_len
            anchor = pos
            # Seed hash table near end of match for better ratio
            if pos - 2 < mf_limit and pos >= 2:
                seq2 = int.from_bytes(src[pos - 2 : pos + 2], "little")
                h2 = ((seq2 * 2654435761) & 0xFFFFFFFF) >> (32 - hash_log)
                hash_table[h2] = pos - 2
        else:
            pos += 1

    # Emit final literals
    lit_len = n - anchor
    tok_lit = 15 if lit_len >= 15 else lit_len
    out.append(tok_lit << 4)
    if lit_len >= 15:
        write_len(lit_len - 15)
    if lit_len > 0:
        out.extend(src[anchor:n])
    return bytes(out)


def lz4_decompress_block(comp: bytes, expected_size: int) -> bytes:
    """Self-test verifier matching the exact C++ decoder."""
    out = bytearray()
    i = 0
    clen = len(comp)
    while i < clen:
        tok = comp[i]
        i += 1
        lit_len = tok >> 4
        if lit_len == 15:
            while True:
                b = comp[i]
                i += 1
                lit_len += b
                if b != 255:
                    break
        out.extend(comp[i : i + lit_len])
        i += lit_len
        if i >= clen:
            break
        offset = comp[i] | (comp[i + 1] << 8)
        i += 2
        if offset == 0 or offset > len(out):
            raise ValueError(f"Bad LZ4 offset {offset}")
        m_len = (tok & 0x0F) + 4
        if (tok & 0x0F) == 15:
            while True:
                b = comp[i]
                i += 1
                m_len += b
                if b != 255:
                    break
        start = len(out) - offset
        for k in range(m_len):
            out.append(out[start + k])
    if len(out) != expected_size:
        raise ValueError(f"LZ4 size mismatch: {len(out)} != {expected_size}")
    return bytes(out)


# ---------------------------------------------------------------------------
# AutoEq metadata classification (grounded in AutoEq dbtools/db.ipynb)
# ---------------------------------------------------------------------------
FORM_OVER_EAR = 0
FORM_ON_EAR = 1
FORM_IN_EAR = 2
FORM_EARBUD = 3


def classify_rig(source: str, rig_folder: str) -> Tuple[int, int, int, str]:
    """Returns (form_factor, authority, target_bass_db_x100, rig_display)."""
    rf_low = rig_folder.lower()
    src_low = source.lower()

    if "earbud" in rf_low:
        form = FORM_EARBUD
    elif "in-ear" in rf_low:
        form = FORM_IN_EAR
    elif "on-ear" in rf_low:
        form = FORM_ON_EAR
    else:
        form = FORM_OVER_EAR

    # Target bass shelf gain applied by AutoEq dbtools/db.ipynb:
    #   over-ear / on-ear -> +6.0 dB (Harman OE 2018 / HMS / EARS+711 / LMG 5128)
    #   in-ear 5128 / 4620 -> +6.5 dB (JM-1 with Harman treble filter)
    #   in-ear / earbud 711/GRAS/HMS -> +8.0 dB (AutoEq in-ear)
    #   HypetheSonics GRAS RA0045 in-ear -> +6.0 dB (uses Harman over-ear 2018 without bass)
    if form in (FORM_OVER_EAR, FORM_ON_EAR):
        target_bass_x100 = 600
    elif "5128" in rf_low or "4620" in rf_low:
        target_bass_x100 = 650
    elif src_low == "hypethesonics" and "ra0045" in rf_low:
        target_bass_x100 = 600
    elif form == FORM_EARBUD and src_low in ("regan cipher", "super review"):
        target_bass_x100 = 600
    else:
        target_bass_x100 = 800

    # Short human-readable rig tag
    rig_disp = ""
    if "5128" in rf_low:
        rig_disp = "B&K 5128"
    elif "4620" in rf_low:
        rig_disp = "B&K 4620"
    elif "43ag" in rf_low:
        rig_disp = "GRAS 43AG"
    elif "ra0045" in rf_low:
        rig_disp = "GRAS RA0045"
    elif "hms" in rf_low:
        rig_disp = "HMS II.3"
    elif "ears" in rf_low:
        rig_disp = "EARS+711"
    elif "711" in rf_low:
        rig_disp = "IEC 711"

    # Measurement authority ranking (0..100)
    if form in (FORM_OVER_EAR, FORM_ON_EAR):
        if src_low == "oratory1990":
            auth = 100
        elif src_low == "crinacle" and "43ag" in rf_low:
            auth = 94
        elif src_low == "rtings" and "5128" in rf_low:
            auth = 90
        elif src_low == "rtings":
            auth = 85
        elif src_low == "kuulokenurkka":
            auth = 80
        elif src_low == "hypethesonics":
            auth = 76
        elif src_low == "innerfidelity":
            auth = 74
        elif src_low == "headphone.com legacy":
            auth = 70
        elif src_low == "crinacle":
            auth = 66
        else:
            auth = 55
    else:
        if src_low == "crinacle" and "4620" in rf_low:
            auth = 100
        elif src_low == "rtings" and "5128" in rf_low:
            auth = 96
        elif src_low == "oratory1990":
            auth = 94
        elif src_low == "hypethesonics" and ("5128" in rf_low or "ra0045" in rf_low):
            auth = 90
        elif src_low == "crinacle":
            auth = 88
        elif src_low == "super review":
            auth = 80
        elif src_low == "rtings":
            auth = 76
        elif src_low == "innerfidelity":
            auth = 68
        elif src_low == "headphone.com legacy":
            auth = 64
        else:
            auth = 55

    return form, auth, target_bass_x100, rig_disp


FILTER_RE = re.compile(
    r"^Filter\s*\d*\s*:\s*ON\s+(PK|PEQ|LSC|LS|LSQ|HSC|HS|HSQ)\s+"
    r"Fc\s+([0-9.]+)\s*Hz\s+Gain\s+([-+]?[0-9.]+)\s*dB\s+Q\s+([0-9.]+)",
    re.IGNORECASE,
)


def parse_peq_text(text: str) -> List[Tuple[int, int, int, int]]:
    bands: List[Tuple[int, int, int, int]] = []
    for raw_line in text.splitlines():
        line = raw_line.strip().lstrip("\ufeff")
        m = FILTER_RE.match(line)
        if not m:
            continue
        t_str = m.group(1).upper()
        if t_str in ("PK", "PEQ"):
            ftype = 0
        elif t_str in ("LSC", "LS", "LSQ"):
            ftype = 1
        else:
            ftype = 2
        fc = float(m.group(2))
        gain = float(m.group(3))
        q = float(m.group(4))
        if not (math.isfinite(fc) and math.isfinite(gain) and math.isfinite(q)):
            continue
        if fc < 10.0 or fc > 24000.0 or q <= 0.05 or q > 25.0:
            continue
        if abs(gain) < 0.005:
            continue
        fc_u16 = max(10, min(24000, int(round(fc))))
        gain_i16 = max(-3000, min(3000, int(round(gain * 100.0))))
        q_u16 = max(50, min(25000, int(round(q * 1000.0))))
        bands.append((ftype, fc_u16, gain_i16, q_u16))
        if len(bands) >= 16:
            break
    return bands


def parse_markdown_index(md_text: str) -> List[Tuple[str, str, str, str]]:
    """Balanced-bracket parser for AutoEq INDEX.md / README.md lines.
    Returns list of (display_name, source, rig_folder, leaf_folder)."""
    out: List[Tuple[str, str, str, str]] = []
    for raw_line in md_text.splitlines():
        line = raw_line.strip()
        if not line.startswith("- ["):
            continue
        # Find matching '](' allowing nested brackets inside display name
        depth = 0
        split_idx = -1
        for i in range(2, len(line) - 1):
            ch = line[i]
            if ch == "[":
                depth += 1
            elif ch == "]":
                depth -= 1
                if depth == 0 and line[i + 1] == "(":
                    split_idx = i
                    break
        if split_idx < 0:
            continue
        display_name = line[3:split_idx].strip()
        rest = line[split_idx + 2 :]
        # Prefer ") by " delimiter (immune to nested parens in headphone names)
        end_idx = rest.rfind(") by ")
        if end_idx < 0:
            if rest.endswith(")"):
                end_idx = len(rest) - 1
            else:
                continue
        rel_url = rest[:end_idx].strip()
        if not rel_url.startswith("./"):
            continue
        rel_url = rel_url[2:].rstrip("/")
        decoded = urllib.parse.unquote(rel_url)
        parts = decoded.split("/")
        if len(parts) != 3:
            continue
        src, rig_folder, leaf = parts
        if not src or not rig_folder or not leaf:
            continue
        out.append((display_name, src, rig_folder, leaf))
    return out


def read_git_blob_map(repo: Path) -> Tuple[str, Dict[str, bytes]]:
    sha = subprocess.check_output(
        ["git", "-C", str(repo), "rev-parse", "HEAD"], text=True
    ).strip()

    tree_out = subprocess.check_output(
        ["git", "-C", str(repo), "-c", "core.quotepath=false", "ls-tree", "-r", "-z", "HEAD", "results"],
    )
    wanted: List[Tuple[str, str]] = []
    for entry in tree_out.split(b"\x00"):
        if not entry:
            continue
        meta, path_b = entry.split(b"\t", 1)
        path = path_b.decode("utf-8", errors="surrogateescape")
        if (
            path == "results/INDEX.md"
            or path == "results/README.md"
            or path.endswith(" ParametricEQ.txt")
        ):
            parts = meta.split(b" ")
            blob_sha = parts[2].decode("ascii")
            wanted.append((blob_sha, path))

    print(f"Found {len(wanted)} target blobs in git tree (HEAD {sha[:12]})...")
    proc = subprocess.Popen(
        ["git", "-C", str(repo), "cat-file", "--batch"],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
    )
    assert proc.stdin is not None and proc.stdout is not None
    stdin_payload = ("\n".join(bsha for bsha, _ in wanted) + "\n").encode("ascii")

    # Feed stdin in a helper thread to avoid pipe deadlock on large lists
    import threading

    def feed():
        proc.stdin.write(stdin_payload)
        proc.stdin.close()

    t = threading.Thread(target=feed, daemon=True)
    t.start()

    blobs: Dict[str, bytes] = {}
    for expected_sha, path in wanted:
        header = proc.stdout.readline()
        if not header:
            break
        parts = header.decode("ascii").strip().split(" ")
        if len(parts) < 3 or parts[1] != "blob":
            continue
        size = int(parts[2])
        data = proc.stdout.read(size)
        proc.stdout.read(1)  # trailing LF
        blobs[path] = data

    t.join()
    proc.wait()
    if proc.returncode != 0:
        raise RuntimeError(f"git cat-file failed with code {proc.returncode}")
    return sha, blobs


def build_database(repo: Path, out_path: Path) -> None:
    sha, blobs = read_git_blob_map(repo)
    index_text = blobs["results/INDEX.md"].decode("utf-8")
    readme_text = blobs["results/README.md"].decode("utf-8")

    recommended_keys = set()
    for _disp, src, rig, leaf in parse_markdown_index(readme_text):
        recommended_keys.add((src, rig, leaf))

    index_entries = parse_markdown_index(index_text)
    print(f"Parsed {len(index_entries)} index entries ({len(recommended_keys)} recommended).")

    # Build source table & entry records
    source_key_to_idx: Dict[Tuple[str, str], int] = {}
    sources: List[dict] = []
    entries: List[dict] = []
    seen_keys = set()
    missing_peq = 0

    for disp_name, src, rig_folder, leaf in index_entries:
        key = (src, rig_folder, leaf)
        if key in seen_keys:
            continue
        seen_keys.add(key)

        peq_git_path = f"results/{src}/{rig_folder}/{leaf}/{leaf} ParametricEQ.txt"
        raw_blob = blobs.get(peq_git_path)
        if raw_blob is None:
            missing_peq += 1
            continue
        bands = parse_peq_text(raw_blob.decode("utf-8", errors="replace"))
        if not bands:
            missing_peq += 1
            continue

        skey = (src, rig_folder)
        if skey not in source_key_to_idx:
            form, auth, target_bass_x100, rig_disp = classify_rig(src, rig_folder)
            source_key_to_idx[skey] = len(sources)
            sources.append(
                {
                    "source_name": src,
                    "rig_folder": rig_folder,
                    "rig_display": rig_disp,
                    "form": form,
                    "authority": auth,
                    "target_bass_x100": target_bass_x100,
                    "hd650_idx": -1,
                }
            )
        sidx = source_key_to_idx[skey]
        eidx = len(entries)
        entries.append(
            {
                "name": disp_name,
                "folder_diff": "" if leaf == disp_name else leaf,
                "source_idx": sidx,
                "flags": 1 if key in recommended_keys else 0,
                "bands": bands,
            }
        )
        # Exact same-rig Sennheiser HD 650 reference binding (Over-Ear only)
        if disp_name == "Sennheiser HD 650" and sources[sidx]["form"] == FORM_OVER_EAR:
            sources[sidx]["hd650_idx"] = eidx

    # Sort entries alphabetically by lowercase name then descending authority for faster UX & better LZ4 ratio
    old_to_new: Dict[int, int] = {}
    order = sorted(
        range(len(entries)),
        key=lambda i: (
            entries[i]["name"].lower(),
            -sources[entries[i]["source_idx"]]["authority"],
            sources[entries[i]["source_idx"]]["source_name"].lower(),
        ),
    )
    sorted_entries = []
    for new_i, old_i in enumerate(order):
        old_to_new[old_i] = new_i
        sorted_entries.append(entries[old_i])
    entries = sorted_entries
    for s in sources:
        if s["hd650_idx"] >= 0:
            s["hd650_idx"] = old_to_new[s["hd650_idx"]]

    hd650_sources = sum(1 for s in sources if s["hd650_idx"] >= 0)
    print(
        f"Collected {len(entries)} valid entries across {len(sources)} (source, rig) buckets "
        f"({hd650_sources} over-ear buckets with exact same-rig HD 650; {missing_peq} skipped)."
    )

    # Pack string pool (deduplicated)
    str_pool = bytearray()
    str_cache: Dict[str, Tuple[int, int]] = {}

    def intern(s: str) -> Tuple[int, int]:
        if not s:
            return (0, 0)
        if s in str_cache:
            return str_cache[s]
        b = s.encode("utf-8")
        off = len(str_pool)
        str_pool.extend(b)
        pair = (off, len(b))
        str_cache[s] = pair
        return pair

    # Serialize uncompressed payload
    payload = bytearray()
    src_records = bytearray()
    for s in sources:
        so, sl = intern(s["source_name"])
        fo, fl = intern(s["rig_folder"])
        do, dl = intern(s["rig_display"])
        src_records.extend(
            struct.pack(
                "<IHIHIHBBhi",
                so,
                sl,
                fo,
                fl,
                do,
                dl,
                s["form"],
                s["authority"],
                s["target_bass_x100"],
                s["hd650_idx"],
            )
        )

    entry_records = bytearray()
    for e in entries:
        no, nl = intern(e["name"])
        lo, ll = intern(e["folder_diff"])
        bands = e["bands"]
        entry_records.extend(
            struct.pack(
                "<IHIHHBB",
                no,
                nl,
                lo,
                ll,
                e["source_idx"],
                len(bands),
                e["flags"],
            )
        )
        for ftype, fc_u16, gain_i16, q_u16 in bands:
            entry_records.extend(struct.pack("<BHhH", ftype, fc_u16, gain_i16, q_u16))

    payload.extend(struct.pack("<III", len(sources), len(entries), len(str_pool)))
    payload.extend(src_records)
    payload.extend(entry_records)
    payload.extend(str_pool)

    uncompressed = bytes(payload)
    crc = zlib.crc32(uncompressed) & 0xFFFFFFFF
    compressed = lz4_compress_block(uncompressed)

    # Round-trip self-test!
    check = lz4_decompress_block(compressed, len(uncompressed))
    assert check == uncompressed, "LZ4 self-test mismatch!"

    sha_bytes = sha.encode("ascii")[:40].ljust(40, b"\x00")
    header = struct.pack(
        "<8sIIIII40sI",
        MAGIC,
        FORMAT_VERSION,
        FLAG_LZ4_RAW,
        len(uncompressed),
        len(compressed),
        crc,
        sha_bytes,
        0,
    )
    assert len(header) == 72

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(header + compressed)
    ratio = 100.0 * len(compressed) / max(1, len(uncompressed))
    print(
        f"Wrote {out_path}: {len(header) + len(compressed):,} bytes "
        f"(uncompressed {len(uncompressed):,} bytes, LZ4 ratio {ratio:.1f}%, CRC32=0x{crc:08X})"
    )


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", required=True, type=Path, help="Path to jaakkopasanen/AutoEq git repo")
    ap.add_argument("--out", default=Path("assets/autoeq_db.bin"), type=Path)
    args = ap.parse_args()
    build_database(args.repo, args.out)


if __name__ == "__main__":
    main()
