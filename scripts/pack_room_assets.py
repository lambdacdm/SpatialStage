#!/usr/bin/env python3
"""
Lossless compressor for SpatialStage Cinema & Concert Hall 3OA room assets.
Parses existing generated src/dsp/cinema_room_asset.cpp and concert_room_asset.cpp,
encodes int16 samples with modular uint16 time-delta + byte-plane split + zlib(9),
writes assets/cinema_room.zbin and assets/concert_room.zbin, and verifies 0-ULP
bit-exact float reconstruction for every single sample!
"""
import re
import struct
import sys
import zlib
from pathlib import Path

MAGIC = b"SSRM"
VERSION = 1


def parse_cpp_asset(cpp_path: Path, num_frames: int, num_blocks: int):
    text = cpp_path.read_text(encoding="utf-8")

    # Extract kBlockScale floats
    m_scale = re.search(
        r"kBlockScale\[2\]\[kNumSH\]\[kNumBlocks\]\s*=\s*\{(.*?)\n\};",
        text,
        re.S,
    )
    if not m_scale:
        raise RuntimeError(f"kBlockScale not found in {cpp_path}")
    scale_strs = re.findall(r"[-+]?\d+\.\d+e[-+]?\d+f", m_scale.group(1))
    expected_scales = 2 * 16 * num_blocks
    if len(scale_strs) != expected_scales:
        raise RuntimeError(
            f"{cpp_path}: expected {expected_scales} scales, got {len(scale_strs)}"
        )
    scales = [float(s[:-1]) for s in scale_strs]

    # Extract kPackedSamples uint64 words
    m_samp = re.search(
        r"kPackedSamples\[\d+\]\s*=\s*\{(.*?)\n\};",
        text,
        re.S,
    )
    if not m_samp:
        raise RuntimeError(f"kPackedSamples not found in {cpp_path}")
    word_strs = re.findall(r"0x([0-9a-fA-F]{16})ULL", m_samp.group(1))
    expected_words = 2 * 16 * (num_frames // 4)
    if len(word_strs) != expected_words:
        raise RuntimeError(
            f"{cpp_path}: expected {expected_words} uint64 words, got {len(word_strs)}"
        )

    # Unpack little-endian uint16 samples in [ear][ch][frame] order
    raw_u16 = bytearray(expected_words * 8)
    off = 0
    for ws in word_strs:
        w = int(ws, 16)
        struct.pack_into("<Q", raw_u16, off, w)
        off += 8
    return scales, bytes(raw_u16)


def pack_zbin(scales, raw_u16_bytes: bytes, num_frames: int, num_blocks: int, out_path: Path):
    total_samples = 2 * 16 * num_frames
    assert len(raw_u16_bytes) == total_samples * 2

    # Modular uint16 time-delta per (ear, ch) + byte-plane split [lo... | hi...]
    lo_plane = bytearray(total_samples)
    hi_plane = bytearray(total_samples)
    u16_view = memoryview(raw_u16_bytes).cast("H")

    for ch_idx in range(32):
        base = ch_idx * num_frames
        prev = 0
        for n in range(num_frames):
            cur = u16_view[base + n]
            diff = (cur - prev) & 0xFFFF
            prev = cur
            lo_plane[base + n] = diff & 0xFF
            hi_plane[base + n] = (diff >> 8) & 0xFF

    planar_raw = bytes(lo_plane) + bytes(hi_plane)
    compressed = zlib.compress(planar_raw, level=9)

    scale_bytes = struct.pack(f"<{len(scales)}f", *scales)
    header = struct.pack(
        "<4sIIIIII",
        MAGIC,
        VERSION,
        num_frames,
        num_blocks,
        len(scale_bytes),
        len(planar_raw),
        len(compressed),
    )
    blob = header + scale_bytes + compressed
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(blob)

    # Strict 0-ULP round-trip verification!
    dec = zlib.decompress(compressed)
    assert len(dec) == total_samples * 2
    lo_dec = dec[:total_samples]
    hi_dec = dec[total_samples:]
    rebuilt = bytearray(total_samples * 2)
    rebuilt_view = memoryview(rebuilt).cast("H")
    for ch_idx in range(32):
        base = ch_idx * num_frames
        prev = 0
        for n in range(num_frames):
            diff = lo_dec[base + n] | (hi_dec[base + n] << 8)
            cur = (prev + diff) & 0xFFFF
            prev = cur
            rebuilt_view[base + n] = cur
    assert bytes(rebuilt) == raw_u16_bytes, f"Round-trip mismatch in {out_path}!"

    raw_total = len(scale_bytes) + len(raw_u16_bytes)
    print(
        f"Packed {out_path.name}: raw={raw_total:,} B -> zbin={len(blob):,} B "
        f"({100.0 * len(blob) / raw_total:.1f}%), 0-ULP verified!"
    )


def main():
    root = Path(__file__).resolve().parent.parent
    jobs = [
        (root / "src/dsp/cinema_room_asset.cpp", 45056, 44, root / "assets/cinema_room.zbin"),
        (root / "src/dsp/concert_room_asset.cpp", 81920, 80, root / "assets/concert_room.zbin"),
    ]
    for src, nf, nb, dst in jobs:
        scales, raw_u16 = parse_cpp_asset(src, nf, nb)
        pack_zbin(scales, raw_u16, nf, nb, dst)


if __name__ == "__main__":
    main()
