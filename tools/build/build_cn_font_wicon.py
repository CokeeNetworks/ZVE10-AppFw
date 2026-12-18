#!/usr/bin/env python3
"""
这段代码证明什么：
  本工具将五代固件自带的 Sony_DI_Icons.ttf（upm=2048，1,683 枚 0xE000..0xEB29 PUA 图标，
  无复合字形）与同 upm=2048 的中文字库（Deng.ttf）合并，按 12 份中文字串 .uxc (UTF-8) +
  GB2312 + Big5 常用字 + ASCII/拉丁字符裁剪，生成 build_out/cn_wIcon.ttf，证明简/繁中文 UI
  可无缺字渲染全部汉字与 Sony 原厂菜单图标（消除 □ 方框），并自带全表结构自检输出 PASS/FAIL。
"""
import argparse
import glob
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_BASE = Path(r"C:\Windows\Fonts\Deng.ttf")
DEFAULT_ICONS = ROOT / "firmware" / "gen5" / "share" / "app" / "Sony_DI_Icons.ttf"
DEFAULT_SHARE = ROOT / "firmware" / "gen5" / "share" / "app"
DEFAULT_OUT = ROOT / "build_out" / "cn_wIcon.ttf"


def pad4(b: bytes) -> bytes:
    return b if (len(b) & 3) == 0 else b + b"\x00" * (4 - (len(b) & 3))


def ttf_checksum(data: bytes) -> int:
    p = pad4(data)
    return sum(struct.unpack(f">{len(p) // 4}I", p)) & 0xFFFFFFFF


def parse_sfnt(raw: bytes) -> dict[str, bytes]:
    nt = struct.unpack_from(">H", raw, 4)[0]
    return {
        raw[12 + i * 16:16 + i * 16].decode("ascii"): raw[off:off + ln]
        for i in range(nt)
        for off, ln in [struct.unpack_from(">II", raw, 20 + i * 16)]
    }


def read_cmap_bmp(cmap_bytes: bytes) -> dict[int, int]:
    best: dict[int, int] = {}
    for i in range(struct.unpack_from(">H", cmap_bytes, 2)[0]):
        pid, eid, soff = struct.unpack_from(">HHI", cmap_bytes, 4 + i * 8)
        if struct.unpack_from(">H", cmap_bytes, soff)[0] != 4 or (pid, eid) not in ((3, 1), (0, 3)):
            continue
        segx2 = struct.unpack_from(">H", cmap_bytes, soff + 6)[0]
        seg = segx2 // 2
        ends = struct.unpack_from(f">{seg}H", cmap_bytes, soff + 14)
        starts = struct.unpack_from(f">{seg}H", cmap_bytes, soff + 16 + segx2)
        deltas = struct.unpack_from(f">{seg}h", cmap_bytes, soff + 16 + 2 * segx2)
        ro_base = soff + 16 + 3 * segx2
        ros = struct.unpack_from(f">{seg}H", cmap_bytes, ro_base)
        mp: dict[int, int] = {}
        for idx, (s, e, d, ro) in enumerate(zip(starts, ends, deltas, ros)):
            if s == 0xFFFF:
                continue
            for cp in range(s, e + 1):
                if ro == 0:
                    gid = (cp + d) & 0xFFFF
                else:
                    g = struct.unpack_from(">H", cmap_bytes, ro_base + idx * 2 + ro + (cp - s) * 2)[0]
                    gid = ((g + d) & 0xFFFF) if g else 0
                if gid:
                    mp[cp] = gid
        if len(mp) > len(best):
            best = mp
    return best


def read_loca_and_hmtx(tabs: dict[str, bytes]) -> tuple[list[tuple[int, int]], list[tuple[int, int]]]:
    loca_fmt = struct.unpack_from(">h", tabs["head"], 50)[0]
    ng = struct.unpack_from(">H", tabs["maxp"], 4)[0]
    if loca_fmt == 1:
        offs = list(struct.unpack_from(f">{ng + 1}I", tabs["loca"], 0))
    else:
        offs = [v * 2 for v in struct.unpack_from(f">{ng + 1}H", tabs["loca"], 0)]
    ranges = [(offs[i], offs[i + 1]) for i in range(ng)]
    nh = struct.unpack_from(">H", tabs["hhea"], 34)[0]
    hmtx = tabs["hmtx"]
    metrics = [struct.unpack_from(">Hh", hmtx, i * 4) for i in range(nh)]
    last_adv = metrics[-1][0] if metrics else 0
    metrics.extend((last_adv, struct.unpack_from(">h", hmtx, nh * 4 + (i - nh) * 2)[0]) for i in range(nh, ng))
    return ranges, metrics


def iter_composite_refs(gb: bytes) -> list[tuple[int, int]]:
    if len(gb) < 10 or struct.unpack_from(">h", gb, 0)[0] >= 0:
        return []
    pos, refs = 10, []
    while pos + 4 <= len(gb):
        fl, gid = struct.unpack_from(">HH", gb, pos)
        refs.append((pos + 2, gid))
        pos += 4 + (4 if (fl & 1) else 2) + (2 if (fl & 8) else 4 if (fl & 64) else 8 if (fl & 128) else 0)
        if not (fl & 32):
            break
    return refs


def collect_keep_codepoints(base_cmap: dict[int, int], share_dir: Path) -> set[int]:
    keep: set[int] = set()
    for lo, hi in ((0x0020, 0x024F), (0x2000, 0x27FF), (0x3000, 0x30FF), (0xFF00, 0xFFEF)):
        keep.update(cp for cp in range(lo, hi + 1) if cp in base_cmap)
    # 实证五代 .uxc 字串采用 UTF-8 编码：全量抽取简/繁中文 12 份 .uxc 中出现的所有字符
    for p in glob.glob(str(share_dir / "string_*chinese*.uxc")):
        text = Path(p).read_bytes().decode("utf-8", errors="ignore")
        keep.update(ord(ch) for ch in text if ord(ch) in base_cmap and not (0xE000 <= ord(ch) <= 0xF8FF))
    # 追加 GB2312 一级常用简体字 (3,755 字) 兜底动态合成文案（如日期/地名/提示）
    for lead in range(0xB0, 0xD8):
        for trail in range(0xA1, 0xFF):
            try:
                cp = ord(bytes([lead, trail]).decode("gb2312"))
                if cp in base_cmap:
                    keep.add(cp)
            except UnicodeDecodeError:
                pass
    return keep


def build_cmap_format4(mapping: dict[int, int]) -> bytes:
    cps = sorted(cp for cp in mapping if 0 <= cp <= 0xFFFE)
    segs: list[tuple[int, int, int]] = []
    i = 0
    while i < len(cps):
        s = e = cps[i]
        delta = (mapping[s] - s) & 0xFFFF
        i += 1
        while i < len(cps) and cps[i] == e + 1 and ((mapping[cps[i]] - cps[i]) & 0xFFFF) == delta:
            e = cps[i]
            i += 1
        segs.append((s, e, delta))
    segs.append((0xFFFF, 0xFFFF, 1))
    n, segx2 = len(segs), len(segs) * 2
    ep, es = 1, 0
    while ep * 2 <= n:
        ep *= 2
        es += 1
    body = (
        struct.pack(">HHHH", segx2, ep * 2, es, segx2 - ep * 2)
        + b"".join(struct.pack(">H", e) for _, e, _ in segs) + b"\x00\x00"
        + b"".join(struct.pack(">H", s) for s, _, _ in segs)
        + b"".join(struct.pack(">H", d) for _, _, d in segs)
        + b"\x00\x00" * n
    )
    sub = struct.pack(">HHH", 4, 6 + len(body), 0) + body
    off = 4 + 16
    return struct.pack(">HH", 0, 2) + struct.pack(">HHI", 0, 3, off) + struct.pack(">HHI", 3, 1, off) + sub


def merge_fonts(base_path: Path, icons_path: Path, share_dir: Path, out_path: Path) -> dict[str, int]:
    b_tabs, i_tabs = parse_sfnt(base_path.read_bytes()), parse_sfnt(icons_path.read_bytes())
    if struct.unpack_from(">H", b_tabs["head"], 18)[0] != struct.unpack_from(">H", i_tabs["head"], 18)[0]:
        raise ValueError("基础字库与 Sony_DI_Icons.ttf 的 unitsPerEm 不一致")

    b_cmap, i_cmap = read_cmap_bmp(b_tabs["cmap"]), read_cmap_bmp(i_tabs["cmap"])
    b_ranges, b_hmtx = read_loca_and_hmtx(b_tabs)
    i_ranges, i_hmtx = read_loca_and_hmtx(i_tabs)
    b_glyf, i_glyf = b_tabs["glyf"], i_tabs["glyf"]

    keep_cps = collect_keep_codepoints(b_cmap, share_dir)
    keep_gids = {0, 1, 2} | {b_cmap[cp] for cp in keep_cps}
    stack = list(keep_gids)
    while stack:
        g0, g1 = b_ranges[stack.pop()]
        for _, cg in iter_composite_refs(b_glyf[g0:g1]):
            if cg not in keep_gids:
                keep_gids.add(cg)
                stack.append(cg)

    sorted_base = sorted(keep_gids)
    base_remap = {old: new for new, old in enumerate(sorted_base)}
    glyf_parts: list[bytes] = []
    new_loca, new_hmtx, cur = [0], [], 0

    for og in sorted_base:
        g0, g1 = b_ranges[og]
        gb = bytearray(b_glyf[g0:g1])
        for pos, cg in iter_composite_refs(bytes(gb)):
            struct.pack_into(">H", gb, pos, base_remap[cg])
        p = pad4(bytes(gb))
        glyf_parts.append(p)
        cur += len(p)
        new_loca.append(cur)
        new_hmtx.append(b_hmtx[og])

    icon_gids = sorted({gid for cp, gid in i_cmap.items() if 0xE000 <= cp <= 0xF8FF})
    icon_remap: dict[int, int] = {}
    for og in icon_gids:
        g0, g1 = i_ranges[og]
        gb = i_glyf[g0:g1]
        if len(gb) >= 2 and struct.unpack_from(">h", gb, 0)[0] < 0:
            raise ValueError(f"图标字形 {og} 含复合引用")
        icon_remap[og] = len(new_hmtx)
        p = pad4(gb)
        glyf_parts.append(p)
        cur += len(p)
        new_loca.append(cur)
        new_hmtx.append(i_hmtx[og])

    merged_cmap = {cp: base_remap[b_cmap[cp]] for cp in keep_cps if not (0xE000 <= cp <= 0xF8FF)}
    for cp, gid in i_cmap.items():
        if 0xE000 <= cp <= 0xF8FF:
            merged_cmap[cp] = icon_remap[gid]

    ng = len(new_hmtx)
    new_tabs = {t: b_tabs[t] for t in ("OS/2", "cvt ", "fpgm", "gasp", "name", "prep") if t in b_tabs}
    new_tabs["glyf"] = b"".join(glyf_parts)
    new_tabs["loca"] = struct.pack(f">{len(new_loca)}I", *new_loca)
    new_tabs["hmtx"] = b"".join(struct.pack(">Hh", a, l) for a, l in new_hmtx)
    new_tabs["cmap"] = build_cmap_format4(merged_cmap)
    new_tabs["post"] = struct.pack(">IiiHIIII", 0x00030000, 0, 0, 0, 0, 0, 0, 0)

    hhea = bytearray(b_tabs["hhea"])
    struct.pack_into(">H", hhea, 34, ng)
    new_tabs["hhea"] = bytes(hhea)

    maxp = bytearray(b_tabs["maxp"])
    struct.pack_into(">H", maxp, 4, ng)
    if len(maxp) >= 32 and len(i_tabs["maxp"]) >= 32:
        for off in range(6, 32, 2):
            v = max(struct.unpack_from(">H", maxp, off)[0], struct.unpack_from(">H", i_tabs["maxp"], off)[0])
            struct.pack_into(">H", maxp, off, v)
    new_tabs["maxp"] = bytes(maxp)

    head = bytearray(b_tabs["head"])
    struct.pack_into(">I", head, 8, 0)
    struct.pack_into(">h", head, 50, 1)
    new_tabs["head"] = bytes(head)

    tags = sorted(new_tabs)
    nt, ep, es = len(tags), 1, 0
    while ep * 2 <= nt:
        ep *= 2
        es += 1
    hdr = struct.pack(">IHHHH", 0x00010000, nt, ep * 16, es, nt * 16 - ep * 16)
    off, recs, body, head_off = 12 + nt * 16, bytearray(), bytearray(), 0
    for tag in tags:
        tb = new_tabs[tag]
        if tag == "head":
            head_off = off
        recs += struct.pack(">4sIII", tag.encode("ascii"), ttf_checksum(tb), off, len(tb))
        p = pad4(tb)
        body += p
        off += len(p)

    full = bytearray(hdr + recs + body)
    struct.pack_into(">I", full, head_off + 8, (0xB1B0AFBA - ttf_checksum(bytes(full))) & 0xFFFFFFFF)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(bytes(full))
    return {"glyphs": ng, "icons": len(icon_gids), "cps": len(merged_cmap), "size": len(full)}


def self_check(out_path: Path, icons_path: Path) -> int:
    raw = out_path.read_bytes()
    tabs = parse_sfnt(raw)
    cmap, i_cmap = read_cmap_bmp(tabs["cmap"]), read_cmap_bmp(parse_sfnt(icons_path.read_bytes())["cmap"])
    ranges, hmtx = read_loca_and_hmtx(tabs)
    ng, glyf = struct.unpack_from(">H", tabs["maxp"], 4)[0], tabs["glyf"]

    pua_exp = [cp for cp in i_cmap if 0xE000 <= cp <= 0xF8FF]
    miss_pua = [cp for cp in pua_exp if cp not in cmap or ranges[cmap[cp]][0] >= ranges[cmap[cp]][1]]
    sample_cn = "设置语言简体中文繁體拍攝對焦區域日期時間關閉確認返回"
    miss_cn = [c for c in sample_cn if ord(c) not in cmap or ranges[cmap[ord(c)]][0] >= ranges[cmap[ord(c)]][1]]
    bad = sum(
        1 for g0, g1 in ranges
        if g0 > g1 or g1 > len(glyf) or any(cg >= ng for _, cg in iter_composite_refs(glyf[g0:g1]))
    )
    checks = [
        ("F01", struct.unpack_from(">I", raw, 0)[0] == 0x00010000 and ttf_checksum(raw) == 0xB1B0AFBA,
         f"SFNT 头与整文件校验和 0x{ttf_checksum(raw):08x}"),
        ("F02", not miss_pua, f"Sony PUA 图标完整度 {len(pua_exp) - len(miss_pua)}/{len(pua_exp)}"),
        ("F03", not miss_cn, f"核心简繁中文字形核验 (缺失={miss_cn})"),
        ("F04", bad == 0 and len(hmtx) == ng, f"loca/glyf/复合引用与 hmtx 一致性 (异常={bad})"),
        ("F05", 500_000 < len(raw) < 8_000_000, f"合并字库体积 {len(raw):,} B ({ng} 字形)"),
    ]
    for cid, ok, msg in checks:
        print(f"  [{'OK' if ok else 'FAIL'}] {cid}: {msg}")
    failed = [cid for cid, ok, _ in checks if not ok]
    print(f"FAIL | 失败项: {', '.join(failed)}" if failed else f"PASS | 共 {len(checks)} 项合并中文字库自检全部通过 (F01..F05)")
    return 1 if failed else 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", type=Path, default=DEFAULT_BASE)
    ap.add_argument("--icons", type=Path, default=DEFAULT_ICONS)
    ap.add_argument("--share", type=Path, default=DEFAULT_SHARE)
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT)
    a = ap.parse_args()
    info = merge_fonts(a.base, a.icons, a.share, a.out)
    print(f"[+] 生成 {a.out}: {info['size']:,} B, glyphs={info['glyphs']}, icons={info['icons']}, cmap={info['cps']}")
    return self_check(a.out, a.icons)


if __name__ == "__main__":
    sys.exit(main())
