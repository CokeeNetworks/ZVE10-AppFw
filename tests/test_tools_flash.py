"""Host-side pytest suite for tools/flash/ (toolkit_session.py, flash_robust.py, camtool/patch_engine.py)."""
from __future__ import annotations

import json
import struct
import sys
import types
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
FLASH_DIR = ROOT / "tools" / "flash"
CAMTOOL_DIR = FLASH_DIR / "camtool"

# Stub bootstrap / check_abi if pyusb is unavailable in headless CI
if "bootstrap" not in sys.modules:
    sys.modules["bootstrap"] = types.ModuleType("bootstrap")
if "check_abi" not in sys.modules:
    sys.modules["check_abi"] = types.ModuleType("check_abi")

sys.path.insert(0, str(FLASH_DIR))
sys.path.insert(0, str(CAMTOOL_DIR))

import flash_robust as fr  # noqa: E402
import patch_engine as pe  # noqa: E402
import toolkit_session as ts  # noqa: E402


# ---------------------------------------------------------------------------
# 1. toolkit_session.py
# ---------------------------------------------------------------------------

def test_merge_ranges_contiguous_and_overlap():
    merged = ts.merge_ranges([(8192, b"B" * 4096), (0, b"A" * 4096), (4096, b"C" * 4096)])
    assert len(merged) == 1
    assert merged[0][0] == 0
    assert merged[0][1] == b"A" * 4096 + b"C" * 4096 + b"B" * 4096

    disjoint = ts.merge_ranges([(0, b"A" * 4096), (16384, b"D" * 4096)])
    assert len(disjoint) == 2

    with pytest.raises(ValueError, match="重叠"):
        ts.merge_ranges([(0, b"A" * 8192), (4096, b"B" * 4096)])


def test_slice_ranges_for_sparse_alignment_and_splitting():
    big = b"\x55" * (12 * 4096)
    slices = ts.slice_ranges_for_sparse([(4096, big)], max_slice_bytes=4 * 4096)
    assert [(off, len(d)) for off, d in slices] == [
        (4096, 16384),
        (20480, 16384),
        (36864, 16384),
    ]

    with pytest.raises(ValueError, match="对齐"):
        ts.slice_ranges_for_sparse([(100, b"A" * 4096)])

    with pytest.raises(ValueError, match="正整数倍"):
        ts.slice_ranges_for_sparse([(0, b"A" * 4096)], max_slice_bytes=1000)


def test_build_sparse_slice_header_and_bounds():
    part_sz = 16 * 4096
    data = b"\xAB" * 8192
    raw = ts.build_sparse_slice(part_sz, 4096, data)
    magic, maj, min_, hdr_sz, chunk_hdr_sz, blk_sz, total_blks, total_chunks, crc = struct.unpack_from(
        "<IHHHHIIII", raw, 0
    )
    assert magic == ts.SPARSE_MAGIC
    assert (maj, min_) == (1, 0)
    assert hdr_sz == ts.SPARSE_HDR_SIZE
    assert chunk_hdr_sz == ts.SPARSE_CHUNK_HDR_SIZE
    assert blk_sz == ts.SPARSE_BLK
    assert total_blks == 16
    assert total_chunks == 2  # SKIP + RAW
    assert crc == 0

    # Offset 0 should emit only 1 chunk (RAW, no SKIP)
    raw0 = ts.build_sparse_slice(part_sz, 0, data)
    _, _, _, _, _, _, _, total_chunks0, _ = struct.unpack_from("<IHHHHIIII", raw0, 0)
    assert total_chunks0 == 1

    # Out-of-bounds write rejected
    with pytest.raises(ValueError, match="越界"):
        ts.build_sparse_slice(part_sz, part_sz - 4096, b"\x00" * 8192)


def test_atomic_save_json_and_format_duration(tmp_path: Path):
    target = tmp_path / "sub" / "progress.json"
    payload = {"key": "k1", "done": [0, 1, 2]}
    ts.atomic_save_json(target, payload)
    assert json.loads(target.read_text(encoding="utf-8")) == payload
    assert not target.with_suffix(".tmp").exists()

    assert ts.format_duration(45) == "45秒"
    assert ts.format_duration(125) == "2分05秒"
    assert ts.format_duration(3661) == "1小时01分01秒"


# ---------------------------------------------------------------------------
# 2. flash_robust.py
# ---------------------------------------------------------------------------

def test_flash_robust_build_slices_for_chunks(tmp_path: Path):
    img = tmp_path / "dummy.bin"
    chunk_sz = 64 * 1024
    img.write_bytes(b"".join(bytes([i]) * chunk_sz for i in range(6)))

    slices = fr.build_slices_for_chunks(img, [0, 1, 4, 5], chunk_sz, max_slice_bytes=128 * 1024)
    assert len(slices) == 2
    assert slices[0][0] == 0 and slices[0][2] == [0, 1]
    assert slices[1][0] == 4 * chunk_sz and slices[1][2] == [4, 5]


def test_flash_robust_progress_isolation_and_corrupt_recovery(tmp_path: Path, monkeypatch):
    prog = tmp_path / "progress.json"
    monkeypatch.setattr(fr, "PROGRESS_FILE", prog)

    fr.save_progress("key_A", {3, 1, 2})
    assert fr.load_progress("key_A") == {1, 2, 3}
    assert fr.load_progress("key_B") == set()

    prog.write_text("{corrupt_json", encoding="utf-8")
    assert fr.load_progress("key_A") == set()


def test_flash_robust_blocks_wbi_sector_without_flag(tmp_path: Path, monkeypatch):
    img = tmp_path / "img.bin"
    img.write_bytes(b"\x00" * (256 * 1024))
    monkeypatch.setattr(
        sys, "argv", ["flash_robust.py", "--image", str(img), "--partition", "nflasha5", "--dry-run"]
    )
    assert fr.main() == 1

    monkeypatch.setattr(
        sys, "argv", ["flash_robust.py", "--image", str(img), "--start-lba", "0x2C000", "--dry-run"]
    )
    assert fr.main() == 1


# ---------------------------------------------------------------------------
# 3. camtool/patch_engine.py
# ---------------------------------------------------------------------------

def test_patch_engine_loads_touch_nav_recipe():
    recipe = pe.load_recipe("touch_nav")
    assert recipe["name"] == "touch_nav"
    assert recipe["target_file"] == "/usr/lib/libObj.so"
    assert len(recipe["patches"]) == 2
    cave = recipe["patches"][1]
    assert cave["name"] == "touch_gesture_cave"
    orig_b = bytes.fromhex(cave["orig"])
    patch_b = bytes.fromhex(cave["patch"])
    assert len(orig_b) == 208
    assert len(patch_b) == 208
    assert len(pe.sha256_bytes(orig_b)) == 64


# ---------------------------------------------------------------------------
# 4. restore_factory_pure.py & flash_robust.py 加固回归测试
# ---------------------------------------------------------------------------

def test_restore_factory_pure_fails_closed_on_verify_mismatch_and_missing_wbi(tmp_path: Path, monkeypatch):
    import hashlib
    import restore_factory_pure as rfp

    img = tmp_path / "nflasha15.bin"
    payload = b"\x5a" * 8192
    img.write_bytes(payload)
    img_sha = hashlib.sha256(payload).hexdigest()

    monkeypatch.setattr(rfp, "FACTORY_IMAGE", img)
    monkeypatch.setattr(rfp, "FACTORY_A5", tmp_path / "missing_a5.bin")
    monkeypatch.setattr(rfp, "IMAGE_SIZE", len(payload))
    monkeypatch.setattr(rfp, "EXPECTED_SHA256", img_sha)
    monkeypatch.setattr(rfp, "PROGRESS_FILE", tmp_path / "prog.json")

    # 1) --write-wbi 缺少 nflasha5.bin 必须直接报错返回 1
    monkeypatch.setattr(sys, "argv", ["restore_factory_pure.py", "--write-wbi"])
    assert rfp.main() == 1

    # 2) 回读校验失败必须返回 1，绝不假成功返回 0
    class FakeClient:
        def connect(self, **kw): pass
        def get_partitions(self): return {"nflasha15": (rfp.PARTITION_START_BLOCK * 512, len(payload), 0)}
        def flash_sparse_slices(self, *a, **kw): pass
        def fetch_sha256(self, *a, **kw): return "0" * 64
        def close(self): pass

    monkeypatch.setattr(rfp, "ToolkitFastbootClient", FakeClient)
    monkeypatch.setattr(sys, "argv", ["restore_factory_pure.py", "--fresh", "--max-rounds", "2"])
    assert rfp.main() == 1


def test_flash_robust_verify_failure_rolls_back_done_and_uses_sha_pkey(tmp_path: Path, monkeypatch):
    img = tmp_path / "prod.bin"
    payload = b"\x11" * (256 * 1024)
    img.write_bytes(payload)
    prog = tmp_path / "progress.json"
    monkeypatch.setattr(fr, "PROGRESS_FILE", prog)

    class BadVerifyClient:
        max_download_size = 1024 * 1024
        def connect(self, **kw): pass
        def get_partitions(self): return {"nflasha15": (0x16C000 * 512, len(payload), 0)}
        def flash_sparse_slices(self, *a, **kw): pass
        def fetch_sha256(self, *a, **kw): return "f" * 64
        def close(self): pass

    monkeypatch.setattr(fr, "ToolkitFastbootClient", BadVerifyClient)
    monkeypatch.setattr(
        sys,
        "argv",
        ["flash_robust.py", "--image", str(img), "--flash", "--max-rounds", "1", "--chunk-kb", "256"],
    )
    rc = fr.main()
    assert rc == 2  # 校验失败后撤销 done，剩余块非空返回 2
    img_sha = fr.sha256_file(img)
    expected_pkey = f"toolkit:nflasha15:{img.name}:{img_sha[:16]}@256k"
    assert fr.load_progress(expected_pkey) == set()


# ---------------------------------------------------------------------------
# 5. camtool/patch_engine.py orig_sha256 双模式与回滚解析测试
# ---------------------------------------------------------------------------

def test_patch_engine_orig_sha256_dual_mode_matching():
    orig_bytes = b"\x00\xbf\x01\x20\x70\x47\xde\xad"
    patch_bytes = b"\x00\xbf\x00\x20\x70\x47\xbe\xef"
    orig_sha = pe.sha256_bytes(orig_bytes)

    # 1) Legacy orig hex mode
    legacy_patch = {"name": "legacy_item", "orig": orig_bytes.hex(), "patch": patch_bytes.hex()}
    assert pe._patch_size(legacy_patch) == len(patch_bytes)
    assert pe._matches_orig(orig_bytes, legacy_patch) is True
    assert pe._matches_orig(patch_bytes, legacy_patch) is False
    assert pe._orig_expect_desc(legacy_patch) == orig_bytes.hex()

    # 2) New orig_sha256 mode (case-insensitive hex, no plaintext orig required)
    sha_patch = {"name": "sha_item", "orig_sha256": orig_sha.upper(), "patch": patch_bytes.hex()}
    assert pe._patch_size(sha_patch) == len(patch_bytes)
    assert pe._matches_orig(orig_bytes, sha_patch) is True
    assert pe._matches_orig(patch_bytes, sha_patch) is False
    assert pe._orig_expect_desc(sha_patch) == f"sha256:{orig_sha}"

    # 3) Missing both orig and orig_sha256 must raise ValueError
    with pytest.raises(ValueError, match="缺少 orig 或 orig_sha256"):
        pe._matches_orig(orig_bytes, {"name": "bad_item", "patch": patch_bytes.hex()})

    # 4) Length mismatch in legacy mode must raise ValueError
    with pytest.raises(ValueError, match="长度不一致"):
        pe._patch_size({"name": "len_bad", "orig": "0011", "patch": "00112233"})


def test_patch_engine_resolve_orig_bytes_cached_and_local_backup(monkeypatch):
    orig_bytes = b"\x10\x20\x30\x40\x50\x60\x70\x80"
    patch_bytes = b"\xaa" * 8
    orig_sha = pe.sha256_bytes(orig_bytes)
    sha_patch = {
        "name": "sha_cave",
        "offset_hex": "0x10",
        "orig_sha256": orig_sha,
        "patch": patch_bytes.hex(),
    }
    recipe = {"name": "dummy", "target_file": "/usr/lib/libObj.so"}

    # 1) Prefer verified cached_orig (cmd_apply auto-rollback path)
    resolved = pe._resolve_orig_bytes(sha_patch, recipe, cached_orig={0x10: orig_bytes})
    assert resolved == orig_bytes

    # 2) Fallback to local firmware backup when cached_orig is absent or mismatched
    fw_img = bytearray(b"\x00" * 0x10 + orig_bytes + b"\xff" * 0x10)
    monkeypatch.setattr(pe, "load_local_firmware_bytes", lambda r, lf=None: ("local_fw.so", fw_img))
    cache_list = []
    assert pe._resolve_orig_bytes(sha_patch, recipe, cached_orig=None, local_fw_cache=cache_list) == orig_bytes
    assert len(cache_list) == 1

    # 3) Reject corrupted local backup whose hash does not match orig_sha256
    bad_fw = bytearray(b"\x00" * 0x28)
    monkeypatch.setattr(pe, "load_local_firmware_bytes", lambda r, lf=None: ("bad_fw.so", bad_fw))
    with pytest.raises(RuntimeError, match="拒绝回滚"):
        pe._resolve_orig_bytes(sha_patch, recipe)

    # 4) Reject when neither cached_orig nor local firmware backup is available
    monkeypatch.setattr(pe, "load_local_firmware_bytes", lambda r, lf=None: (None, None))
    with pytest.raises(RuntimeError, match="需要本地原厂备份"):
        pe._resolve_orig_bytes(sha_patch, recipe)
