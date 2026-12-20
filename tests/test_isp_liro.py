"""BIONZ X 4-pipeline LIRO ISP blob build and upstream look importer tests."""

from __future__ import annotations

import importlib.util
import re
import struct
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC_DIR = ROOT / "src"


def _load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


def _make_zvlook_v2(entries: list[dict]) -> bytes:
    bufs = []
    for ent in entries:
        b = bytearray(2204)
        ident = ent["ident"].encode("utf-8")[:31]
        name = ent["name"].encode("utf-8")[:63]
        b[0 : len(ident)] = ident
        b[32 : 32 + len(name)] = name
        struct.pack_into("<I", b, 100, 1 if ent.get("grid_enabled", True) else 0)
        struct.pack_into("<9h", b, 112, *ent["matrix"])
        struct.pack_into("<96I", b, 148, *ent["gamma_10"])
        if ent.get("grid_enabled", True):
            struct.pack_into("<405I", b, 532, *ent["grid1620"])
        struct.pack_into("<24h", b, 2152, *ent["coef24"])
        ecrc = zlib.crc32(b[:-4]) & 0xFFFFFFFF
        struct.pack_into("<I", b, 2200, ecrc)
        bufs.append(bytes(b))
    hdr = struct.pack("<8s3I", b"ZVLOOK01", 2, len(bufs), 2204)
    body = hdr + b"".join(bufs)
    return body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)


def test_liro_blob_build_matches_committed_header() -> None:
    builder = _load_module("build_isp_liro_blob", ROOT / "tools" / "build" / "build_isp_liro_blob.py")
    committed_h = (SRC_DIR / "g4host_bridge_isp_liro_blob.h").read_text(encoding="utf-8")
    m_size = re.search(r"#define\s+G4LIRO_COLOR_BLOB_SIZE\s+(\d+)U", committed_h)
    assert m_size is not None
    committed_size = int(m_size.group(1))
    assert 96 < committed_size <= builder.MAX_BIN_SIZE

    assert builder.main() == 0
    blob = builder.BIN_OUT.read_bytes()
    assert len(blob) == committed_size

    # Verify zero undefined symbols in ELF and odd Thumb-2 entry points in header
    _, undef = builder.extract_flat_binary(builder.ELF_OUT)
    assert undef == []

    fields = struct.unpack_from(f"<6I{builder.CAP_CNT}I{builder.LIVE_CNT}I", blob, 0)
    hdr_magic, proto_ver, code_vma, shm_vma, _sz, sync_fn = fields[:6]
    assert hdr_magic == builder.HDR_MAGIC
    assert proto_ver == builder.PROTO_VER
    assert code_vma == builder.CODE_VMA
    assert shm_vma == builder.SHM_VMA
    hi = code_vma + len(blob)
    for addr in (sync_fn, *fields[6:]):
        assert (addr & 1) == 1 and code_vma <= addr < hi


def test_liro_builtin_looks_header_has_all_12_gen5_presets() -> None:
    looks_h = (SRC_DIR / "g4host_bridge_isp_liro_looks.h").read_text(encoding="utf-8")
    assert "#define G4LIRO_PRESET_COUNT 12u" in looks_h
    for name, wire in [
        ("ST", "0x00u"),
        ("VV", "0x01u"),
        ("VV2", "0x10u"),
        ("NT", "0x02u"),
        ("PT", "0x03u"),
        ("FL", "0x0fu"),
        ("IN", "0x11u"),
        ("SH", "0x12u"),
        ("BW", "0x05u"),
        ("SE", "0x0du"),
        ("FL2", "0x13u"),
        ("FL3", "0x14u"),
    ]:
        assert f'"{name}", {wire}' in looks_h


def test_import_upstream_looks_zvlook_conversion_and_roundtrip() -> None:
    imp = _load_module("import_upstream_looks", ROOT / "tools" / "looks" / "import_upstream_looks.py")
    gamma_10 = [min(1023, (i * 1023) // 95) for i in range(96)]
    grid = [0x00017F02 if i % 2 == 0 else 0 for i in range(405)]
    coef24 = [-20, -30, -40, -10, -45, -35, 0, -60] + [-12, 8, -24, 16, 4, -8, 2, -4] + [-20, 14, -30, 12, 6, -10, 4, -6]
    zv = _make_zvlook_v2([
        {
            "ident": "sony-fl",
            "name": "FL-Test",
            "matrix": [1120, -60, 120, -10, 1030, 5, 10, -20, 1015],
            "gamma_10": gamma_10,
            "grid1620": grid,
            "coef24": coef24,
        }
    ])

    parsed = imp.parse_any_bundle(zv)
    assert len(parsed) == 1
    p = parsed[0]
    assert p.ident == "sony-fl"
    assert (p.flags & imp.FLAG_MATRIX_MUL) == 0  # Dino matrix is absolute
    assert (p.flags & imp.FLAG_DYN_CHROMA) != 0
    assert p.ec_sub0_y96 == [min(65500, y << 6) for y in gamma_10]
    assert p.ec_sub1_exps == list(imp.EXPS_G0S1)
    assert all(p.ec_sub1_y96[i] >= p.ec_sub1_y96[i - 1] for i in range(1, 96))

    # Verify exact coef24 -> (photo_coef + dyn_ref_offset) algebraic identity at 6500K
    for j in range(8):
        assert p.photo_coef[j] - p.dyn_ref_offset[j] == coef24[j]
        assert p.dyn_d1[j] == coef24[8 + j]
        assert p.dyn_d2[j] == coef24[16 + j]

    # ZPLOOK01 v2 serialization roundtrip
    zp = imp.serialize_zplook(parsed)
    reparsed = imp.parse_zplook(zp)
    assert len(reparsed) == 1
    assert reparsed[0].photo_mat == p.photo_mat
    assert reparsed[0].photo_coef == p.photo_coef
    assert reparsed[0].dyn_d1 == p.dyn_d1
    assert reparsed[0].ec_sub1_y96 == p.ec_sub1_y96

    # Corrupted CRC32 must be rejected
    bad = bytearray(zv)
    bad[24] ^= 0x55
    try:
        imp.parse_zvlook(bytes(bad))
        assert False, "Expected ValueError on corrupted ZVLOOK01 CRC32"
    except ValueError:
        pass
