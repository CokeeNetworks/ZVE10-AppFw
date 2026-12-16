#!/usr/bin/env python3
"""Non-destructive SD / staging theme & sound overlay tool for Sony ZV-E10 ASTRA.

Applies a packaged overlay directory containing ``theme.json`` onto a staging root
(such as an SD card tree or unpacked rootfs staging directory) with SHA-256
receipts, original-file backups, safe ``astra.ini`` key overrides, and lossless
``--revert`` support.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import sys
from typing import Any

BACKUP_DIR_NAME = ".astra_overlay_backup"
RECEIPT_FILE_NAME = ".astra_overlay_receipt.json"
DEFAULT_INI_RELPATH = "ASTRA/astra.ini"

_BLOCKED_BASENAMES = {"backup.bin"}
_BLOCKED_SUBSTRINGS = ("/setting/backup.bin", "setting/backup.bin", "/dev/nflasha", "dev/nflasha")
_BLOCKED_DEV_RE = re.compile(r"(^|/)nflasha\d*$")


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fp:
        while True:
            chunk = fp.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def _check_blocked_destination(raw: str) -> None:
    norm = raw.strip().replace("\\", "/").lower()
    stripped = norm.lstrip("/")
    for needle in _BLOCKED_SUBSTRINGS:
        if norm == needle or stripped == needle or stripped.startswith(needle + "/") or needle in stripped:
            raise ValueError(f"Blocked sensitive destination path: {raw!r}")
    parts = [p for p in stripped.split("/") if p]
    if any(p in _BLOCKED_BASENAMES or _BLOCKED_DEV_RE.match(p) for p in parts):
        raise ValueError(f"Blocked sensitive destination target: {raw!r}")


def validate_relpath(raw: str, label: str, check_blocked: bool = False) -> str:
    """Validate that *raw* is a safe relative POSIX path with no traversal."""
    if not isinstance(raw, str) or not raw.strip():
        raise ValueError(f"{label} must be a non-empty string")
    if "\x00" in raw:
        raise ValueError(f"{label} contains NUL byte")
    if check_blocked:
        _check_blocked_destination(raw)

    slash_norm = raw.replace("\\", "/")
    if slash_norm.startswith("/") or slash_norm.startswith("//"):
        raise ValueError(f"{label} must be relative, not absolute: {raw!r}")
    if len(slash_norm) >= 2 and slash_norm[1] == ":" and slash_norm[0].isalpha():
        raise ValueError(f"{label} must not contain Windows drive prefix: {raw!r}")

    parts = [p for p in slash_norm.split("/") if p not in ("", ".")]
    if not parts:
        raise ValueError(f"{label} resolves to empty path: {raw!r}")
    for part in parts:
        if part == "..":
            raise ValueError(f"{label} contains forbidden parent traversal '..': {raw!r}")

    posix_rel = PurePosixPath(*parts).as_posix()
    if check_blocked:
        _check_blocked_destination(posix_rel)
    if parts[0] in (BACKUP_DIR_NAME, RECEIPT_FILE_NAME):
        raise ValueError(f"{label} targets reserved overlay metadata path: {raw!r}")
    return posix_rel


def _ensure_contained(root: Path, rel_posix: str, label: str) -> Path:
    """Resolve *root / rel_posix* and reject symlink escapes outside *root*."""
    root_res = root.resolve()
    candidate = root.joinpath(*rel_posix.split("/"))

    # Walk existing path components to catch symlink hops before target creation.
    probe = root
    for part in rel_posix.split("/"):
        probe = probe / part
        if probe.exists() or probe.is_symlink():
            probe_res = probe.resolve()
            if probe_res != root_res:
                try:
                    probe_res.relative_to(root_res)
                except ValueError as exc:
                    raise ValueError(f"{label} escapes root via symlink: {rel_posix!r}") from exc

    cand_res = candidate.resolve()
    if cand_res == root_res:
        raise ValueError(f"{label} must point inside root, not root itself: {rel_posix!r}")
    try:
        cand_res.relative_to(root_res)
    except ValueError as exc:
        raise ValueError(f"{label} escapes root directory: {rel_posix!r}") from exc
    return candidate


def _format_ini_value(val: Any) -> str:
    if isinstance(val, bool):
        return "1" if val else "0"
    s = str(val)
    if "\n" in s or "\r" in s:
        raise ValueError(f"INI override value must be single-line: {val!r}")
    return s


def merge_ini_text(existing_text: str, overrides: dict[str, Any]) -> str:
    """Merge *overrides* into existing ``astra.ini`` text preserving comments and untouched keys."""
    validated: dict[str, str] = {}
    for k, v in overrides.items():
        if not isinstance(k, str) or not re.fullmatch(r"[A-Za-z0-9_]+", k):
            raise ValueError(f"Invalid astra.ini key: {k!r}")
        validated[k] = _format_ini_value(v)

    lines = existing_text.splitlines(keepends=False)
    seen: set[str] = set()
    out_lines: list[str] = []
    kv_re = re.compile(r"^(\s*)([A-Za-z0-9_]+)(\s*=\s*)([^#;\r\n]*?)(\s*(?:[#;].*)?)$")

    for line in lines:
        m = kv_re.match(line)
        if m and m.group(2) in validated:
            key = m.group(2)
            seen.add(key)
            suffix = m.group(5) or ""
            out_lines.append(f"{m.group(1)}{key}{m.group(3)}{validated[key]}{suffix}")
        else:
            out_lines.append(line)

    for key, val in validated.items():
        if key not in seen:
            out_lines.append(f"{key} = {val}")

    return ("\n".join(out_lines) + "\n") if out_lines else ""


def load_theme_manifest(overlay_dir: Path) -> dict[str, Any]:
    manifest_path = overlay_dir / "theme.json"
    if not manifest_path.is_file():
        raise FileNotFoundError(f"Missing theme.json in {overlay_dir}")
    data = json.loads(manifest_path.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError("theme.json root must be a JSON object")
    if not isinstance(data.get("name"), str) or not data["name"].strip():
        raise ValueError("theme.json missing non-empty 'name'")
    if not isinstance(data.get("version"), str) or not data["version"].strip():
        raise ValueError("theme.json missing non-empty 'version'")
    return data


def _load_existing_receipt(staging_root: Path) -> dict[str, Any] | None:
    receipt_path = staging_root / RECEIPT_FILE_NAME
    if not receipt_path.exists():
        return None
    data = json.loads(receipt_path.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError(f"Corrupted overlay receipt: {receipt_path}")
    return data


def apply_overlay(
    overlay_dir: Path,
    staging_root: Path,
    dry_run: bool = False,
    ini_relpath: str = DEFAULT_INI_RELPATH,
) -> dict[str, Any]:
    """Validate and apply an overlay package onto *staging_root*."""
    overlay_dir = Path(overlay_dir)
    staging_root = Path(staging_root)
    manifest = load_theme_manifest(overlay_dir)
    ini_dst_rel = validate_relpath(ini_relpath, "ini_relpath", check_blocked=True)

    raw_files = manifest.get("files", [])
    if raw_files is None:
        raw_files = []
    if not isinstance(raw_files, list):
        raise ValueError("theme.json 'files' must be a list")

    overrides = manifest.get("astra_ini_overrides", {})
    if overrides is None:
        overrides = {}
    if not isinstance(overrides, dict):
        raise ValueError("theme.json 'astra_ini_overrides' must be a dict")

    # Deduplicate destinations while validating every entry upfront.
    planned_writes: dict[str, bytes] = {}
    for idx, entry in enumerate(raw_files):
        if not isinstance(entry, dict):
            raise ValueError(f"theme.json files[{idx}] must be an object")
        src_rel = validate_relpath(entry.get("src", ""), f"files[{idx}].src", check_blocked=False)
        dst_rel = validate_relpath(entry.get("dst", ""), f"files[{idx}].dst", check_blocked=True)
        src_path = _ensure_contained(overlay_dir, src_rel, f"files[{idx}].src")
        if not src_path.is_file():
            raise FileNotFoundError(f"Overlay source file not found: {src_path}")
        _ensure_contained(staging_root, dst_rel, f"files[{idx}].dst")
        planned_writes[dst_rel] = src_path.read_bytes()

    if overrides:
        if ini_dst_rel in planned_writes:
            base_ini_text = planned_writes[ini_dst_rel].decode("utf-8")
        else:
            ini_target = _ensure_contained(staging_root, ini_dst_rel, "ini_relpath")
            base_ini_text = ini_target.read_text(encoding="utf-8") if ini_target.is_file() else ""
        merged_ini = merge_ini_text(base_ini_text, overrides)
        planned_writes[ini_dst_rel] = merged_ini.encode("utf-8")

    existing_receipt = _load_existing_receipt(staging_root)
    prev_overwritten: dict[str, dict[str, Any]] = {}
    prev_created: dict[str, dict[str, Any]] = {}
    if existing_receipt is not None:
        for item in existing_receipt.get("overwritten", []):
            prev_overwritten[item["dst"]] = dict(item)
        for item in existing_receipt.get("created", []):
            prev_created[item["dst"]] = dict(item)

    overwritten_map = dict(prev_overwritten)
    created_map = dict(prev_created)
    backup_dir = staging_root / BACKUP_DIR_NAME

    actions: list[tuple[str, bytes, bytes | None]] = []
    for dst_rel, new_bytes in planned_writes.items():
        dst_path = _ensure_contained(staging_root, dst_rel, "dst")
        new_sha = _sha256_bytes(new_bytes)

        if dst_rel in prev_overwritten:
            entry = dict(prev_overwritten[dst_rel])
            entry["new_sha256"] = new_sha
            overwritten_map[dst_rel] = entry
            actions.append((dst_rel, new_bytes, None))
        elif dst_rel in prev_created:
            created_map[dst_rel] = {"dst": dst_rel, "new_sha256": new_sha}
            actions.append((dst_rel, new_bytes, None))
        elif dst_path.exists():
            orig_bytes = dst_path.read_bytes()
            orig_sha = _sha256_bytes(orig_bytes)
            overwritten_map[dst_rel] = {
                "dst": dst_rel,
                "backup_rel": dst_rel,
                "orig_sha256": orig_sha,
                "new_sha256": new_sha,
            }
            actions.append((dst_rel, new_bytes, orig_bytes))
        else:
            created_map[dst_rel] = {"dst": dst_rel, "new_sha256": new_sha}
            actions.append((dst_rel, new_bytes, None))

    receipt = {
        "name": manifest["name"],
        "version": manifest["version"],
        "ini_relpath": ini_dst_rel,
        "overwritten": [overwritten_map[k] for k in sorted(overwritten_map)],
        "created": [created_map[k] for k in sorted(created_map)],
    }

    if dry_run:
        return {**receipt, "dry_run": True}

    staging_root.mkdir(parents=True, exist_ok=True)
    for dst_rel, new_bytes, orig_bytes in actions:
        if orig_bytes is not None:
            bkp_path = _ensure_contained(backup_dir, dst_rel, "backup_rel")
            bkp_path.parent.mkdir(parents=True, exist_ok=True)
            bkp_path.write_bytes(orig_bytes)

        dst_path = _ensure_contained(staging_root, dst_rel, "dst")
        dst_path.parent.mkdir(parents=True, exist_ok=True)
        dst_path.write_bytes(new_bytes)

    receipt_path = staging_root / RECEIPT_FILE_NAME
    receipt_path.write_text(json.dumps(receipt, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    return {**receipt, "dry_run": False}


def _prune_empty_parents(path: Path, stop_root: Path) -> None:
    root_res = stop_root.resolve()
    cur = path.parent
    while True:
        try:
            cur_res = cur.resolve()
        except OSError:
            break
        if cur_res == root_res:
            break
        try:
            cur_res.relative_to(root_res)
        except ValueError:
            break
        if cur.is_dir() and not any(cur.iterdir()):
            cur.rmdir()
            cur = cur.parent
        else:
            break


def revert_overlay(staging_root: Path, dry_run: bool = False) -> dict[str, Any]:
    """Restore files overwritten by the overlay and delete created files."""
    staging_root = Path(staging_root)
    receipt_path = staging_root / RECEIPT_FILE_NAME
    if not receipt_path.is_file():
        raise FileNotFoundError(f"Overlay receipt not found: {receipt_path}")

    receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
    backup_dir = staging_root / BACKUP_DIR_NAME
    overwritten = receipt.get("overwritten", [])
    created = receipt.get("created", [])

    # Validate backup hashes and containment before mutating anything.
    restore_ops: list[tuple[Path, Path]] = []
    for item in overwritten:
        dst_rel = validate_relpath(item["dst"], "receipt.overwritten.dst", check_blocked=True)
        bkp_rel = validate_relpath(item["backup_rel"], "receipt.overwritten.backup_rel", check_blocked=False)
        dst_path = _ensure_contained(staging_root, dst_rel, "receipt.overwritten.dst")
        bkp_path = _ensure_contained(backup_dir, bkp_rel, "receipt.overwritten.backup_rel")
        if not bkp_path.is_file():
            raise FileNotFoundError(f"Missing backup file for revert: {bkp_path}")
        if _sha256_file(bkp_path) != item["orig_sha256"]:
            raise ValueError(f"Backup SHA-256 mismatch for {bkp_rel}")
        restore_ops.append((bkp_path, dst_path))

    delete_ops: list[Path] = []
    for item in created:
        dst_rel = validate_relpath(item["dst"], "receipt.created.dst", check_blocked=True)
        delete_ops.append(_ensure_contained(staging_root, dst_rel, "receipt.created.dst"))

    if dry_run:
        return {
            "dry_run": True,
            "restored": [item["dst"] for item in overwritten],
            "removed": [item["dst"] for item in created],
        }

    for bkp_path, dst_path in restore_ops:
        dst_path.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(bkp_path, dst_path)

    for dst_path in delete_ops:
        if dst_path.exists() or dst_path.is_symlink():
            dst_path.unlink()
            _prune_empty_parents(dst_path, staging_root)

    if backup_dir.exists():
        shutil.rmtree(backup_dir)
    if receipt_path.exists():
        receipt_path.unlink()

    return {
        "dry_run": False,
        "restored": [item["dst"] for item in overwritten],
        "removed": [item["dst"] for item in created],
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Apply or revert a non-destructive ZV-E10 ASTRA theme/sound overlay.")
    parser.add_argument("--overlay-dir", type=Path, help="Directory containing theme.json and payload files")
    parser.add_argument("--staging-root", type=Path, required=True, help="Target SD card or rootfs staging directory")
    parser.add_argument("--dry-run", action="store_true", help="Validate and print actions without writing files")
    parser.add_argument("--revert", action="store_true", help="Restore original files using .astra_overlay_receipt.json")
    parser.add_argument("--ini-relpath", default=DEFAULT_INI_RELPATH, help="Relative path to astra.ini inside staging root")
    args = parser.parse_args(argv)

    try:
        if args.revert:
            result = revert_overlay(args.staging_root, dry_run=args.dry_run)
        else:
            if args.overlay_dir is None:
                parser.error("--overlay-dir is required unless --revert is set")
            result = apply_overlay(
                overlay_dir=args.overlay_dir,
                staging_root=args.staging_root,
                dry_run=args.dry_run,
                ini_relpath=args.ini_relpath,
            )
    except (FileNotFoundError, ValueError, json.JSONDecodeError) as exc:
        print(f"[!] {exc}", file=sys.stderr)
        return 1

    print(json.dumps(result, indent=2, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
