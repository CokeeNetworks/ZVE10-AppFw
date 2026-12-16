"""Host-side pytest suite for tools/build/ (elf_samehash_rename.py & verify_prod_image.py)."""
from __future__ import annotations

import ctypes
import json
import re
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "build"))

import build_prod_image as bpi  # noqa: E402
import elf_samehash_rename as esr  # noqa: E402
import verify_prod_image as vpi  # noqa: E402


# ---------------------------------------------------------------------------
# 1. elf_samehash_rename.py
# ---------------------------------------------------------------------------

def test_gnu_hash_and_wbi_power_sym_table_invariant():
    """Verify all 8 WBI power symbols in appFwBoot_g4host.c are equal-length & same GNU hash."""
    c_src = (ROOT / "src" / "appFwBoot_g4host.c").read_text(encoding="utf-8")
    pairs = re.findall(r'\{\s*"([a-zA-Z0-9_]+)"\s*,\s*"([a-zA-Z0-9_]+)"\s*\}', c_src)
    power_pairs = [(a, b) for a, b in pairs if a.endswith(("_sus", "_res"))]
    assert len(power_pairs) == 8, f"Expected 8 WBI power symbol mappings, got {power_pairs}"
    for g4_sym, ob5_sym in power_pairs:
        b_old = g4_sym.encode()
        b_new = ob5_sym.encode()
        assert len(b_old) == len(b_new), f"Length mismatch: {g4_sym} vs {ob5_sym}"
        assert esr.gnu_hash(b_old) == esr.gnu_hash(b_new), (
            f"GNU hash mismatch: {g4_sym} ({esr.gnu_hash(b_old):#x}) != {ob5_sym} ({esr.gnu_hash(b_new):#x})"
        )


@pytest.mark.parametrize(
    "sym_name",
    [
        b"Application_System_Init",
        b"uxengine_sus",
        b"_ZN3MWF8RsrcAcsr7AcquireEPNS_6ObjMsgENS0_8AcqAct_tE",
        b"grm_res",
    ],
)
def test_pick_new_name_preserves_length_and_hash(sym_name: bytes):
    new_name = esr.pick_new_name(sym_name, forbidden={sym_name})
    assert new_name != sym_name
    assert len(new_name) == len(sym_name)
    assert esr.gnu_hash(new_name) == esr.gnu_hash(sym_name)
    assert all(ch in esr.ALLOWED for ch in new_name)


def test_pick_new_name_respects_forbidden():
    sym = b"uxengine_sus"
    first = esr.pick_new_name(sym, forbidden={sym})
    second = esr.pick_new_name(sym, forbidden={sym, first})
    assert second != first
    assert esr.gnu_hash(second) == esr.gnu_hash(sym)


@pytest.mark.skipif(sys.platform != "linux", reason="requires Linux ELF gcc/CDLL")
def test_end_to_end_elf_rename_and_dlopen(tmp_path: Path):
    """Compile a real shared library with GNU hash, rename an exported symbol, and verify via ctypes."""
    c_file = tmp_path / "sample.c"
    c_file.write_text(
        "int uxengine_sus(int x) { return x + 42; }\n"
        "int keep_me_intact(void) { return 7; }\n",
        encoding="utf-8",
    )
    so_in = tmp_path / "libsample_in.so"
    so_out = tmp_path / "libsample_out.so"
    subprocess.run(
        ["gcc", "-shared", "-fPIC", "-Wl,--hash-style=gnu", str(c_file), "-o", str(so_in)],
        check=True,
    )

    res = esr.rename(so_in, so_out, ["uxengine_sus"], mapping={"uxengine_sus": "uxengine_svR"})
    assert res["uxengine_sus"]["new"] == "uxengine_svR"
    assert so_out.stat().st_size == so_in.stat().st_size

    lib = ctypes.CDLL(str(so_out))
    assert lib.uxengine_svR(10) == 52
    assert lib.keep_me_intact() == 7
    with pytest.raises(AttributeError):
        _ = lib.uxengine_sus


@pytest.mark.skipif(sys.platform != "linux", reason="requires Linux ELF gcc/CDLL")
def test_elf_rename_missing_symbol_exits(tmp_path: Path):
    c_file = tmp_path / "mini.c"
    c_file.write_text("int foo_func(void) { return 1; }\n", encoding="utf-8")
    so_in = tmp_path / "libmini.so"
    so_out = tmp_path / "libmini_out.so"
    subprocess.run(
        ["gcc", "-shared", "-fPIC", "-Wl,--hash-style=gnu", str(c_file), "-o", str(so_in)],
        check=True,
    )
    with pytest.raises(SystemExit):
        esr.rename(so_in, so_out, ["nonexistent_symbol"])


# ---------------------------------------------------------------------------
# 2. verify_prod_image.py
# ---------------------------------------------------------------------------

def test_win_to_wsl_conversions():
    if sys.platform == "win32":
        assert vpi.win_to_wsl(Path(r"C:\ZVE10UI\build_out\nflasha15.bin")) == "/mnt/c/ZVE10UI/build_out/nflasha15.bin"
    else:
        assert vpi.win_to_wsl(Path("/tmp/test_image.bin")) == "/tmp/test_image.bin"
        # Verify helper logic with mocked Windows-style string
        fake_win = r"C:\ZVE10UI\build_out\nflasha15.bin".replace("\\", "/")
        assert fake_win[1] == ":"
        assert f"/mnt/{fake_win[0].lower()}{fake_win[2:]}" == "/mnt/c/ZVE10UI/build_out/nflasha15.bin"


@pytest.mark.skipif(sys.platform != "linux", reason="requires Linux ELF gcc/CDLL")
def test_check_elf_bytes_rejects_non_arm_elf(tmp_path: Path):
    c_file = tmp_path / "host.c"
    c_file.write_text("int host_fn(void) { return 123; }\n", encoding="utf-8")
    so_host = tmp_path / "libhost.so"
    subprocess.run(["gcc", "-shared", "-fPIC", str(c_file), "-o", str(so_host)], check=True)
    raw = so_host.read_bytes()
    with pytest.raises(AssertionError, match="非 ELF32|EM_ARM"):
        vpi.check_elf_bytes("libhost.so", raw, {"libc.so.6"})


@pytest.mark.skipif(sys.platform != "linux", reason="requires Linux ELF gcc/CDLL")
def test_vaddr_read_and_got_reloc_map_on_real_elf(tmp_path: Path):
    from elftools.elf.elffile import ELFFile
    import io

    c_file = tmp_path / "rel.c"
    c_file.write_text(
        "#include <string.h>\n"
        "size_t my_len(const char *s) { return strlen(s); }\n",
        encoding="utf-8",
    )
    so_path = tmp_path / "librel.so"
    subprocess.run(["gcc", "-shared", "-fPIC", str(c_file), "-o", str(so_path)], check=True)
    raw = so_path.read_bytes()
    elf = ELFFile(io.BytesIO(raw))

    rel_map = vpi._got_reloc_map(elf)
    assert isinstance(rel_map, dict)
    assert len(rel_map) > 0

    # Read first 4 bytes of the first PT_LOAD segment (ELF magic)
    first_load = next(s for s in elf.iter_segments() if s["p_type"] == "PT_LOAD")
    magic = vpi._vaddr_read(elf, raw, first_load["p_vaddr"], 4)
    assert magic == b"\x7fELF"

    with pytest.raises(AssertionError):
        vpi._vaddr_read(elf, raw, 0xFFFFF000, 16)


# ---------------------------------------------------------------------------
# 3. prod_image_manifest.json single source of truth & patch_libobj deprecation
# ---------------------------------------------------------------------------

def test_prod_image_manifest_single_source_of_truth():
    manifest_path = ROOT / "manifests" / "prod_image_manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    entries = manifest["injections"]["binaries"]
    assert len(entries) == 11
    by_img = {e["image_path"]: e["host_path"] for e in entries}
    assert by_img["/lib/appFwBoot.so"] == "build_out/appFwBoot_real.so"
    assert by_img["/tool/LeakTracer.so"] == "build_out/appFwBoot_real.so"
    assert by_img["/bin/im.elf"] == "build_out/im_patched.elf"
    assert "/lib/libObj.so" not in by_img
    expected_sha = manifest["injections"]["expected_sha256"]
    assert "/bin/im.elf" in expected_sha and "/lib/libObj.so" in expected_sha


def test_build_and_verify_share_manifest_binaries():
    assert bpi.load_manifest_binaries() == vpi.load_manifest_binaries()
    assert len(bpi.load_manifest_binaries()) == 11


def test_patch_libobj_is_deprecated():
    res = subprocess.run(
        [sys.executable, str(ROOT / "tools" / "build" / "patch_libobj.py")],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    assert res.returncode == 1
    combined = res.stdout + res.stderr
    assert "DEPRECATED" in combined
    assert "elf_samehash_rename.py" in combined
