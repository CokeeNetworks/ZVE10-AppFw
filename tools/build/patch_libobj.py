#!/usr/bin/env python3
"""[DEPRECATED] 原地改写 libObj.so .dynstr 会破坏 .gnu.hash，现已废弃。

历史背景：
  早期实验阶段曾尝试用本脚本将四代 libObj.so 的 Application_System_Init
  原地改为不同长度/不同哈希的 Application_G4Old_Init，但该操作会破坏 ELF
  .gnu.hash 查找表，且当前真机生产镜像 (prod_image_manifest.json) 要求严格保持
  出厂 /lib/libObj.so 未修改（由 libIMDB.so me_psid=0x00000083 路由至 appFwBoot.so）。

正确做法：
  1. 真机生产构建与 QEMU 构建均保持原厂 libObj.so 完整不变；
  2. 如确实需要对任何 ELF 导出符号改名且保持动态链接兼容，请使用同长同 GNU Hash 引擎：
     uv run --with pyelftools python tools/build/elf_samehash_rename.py
"""

from __future__ import annotations

import sys


def main() -> int:
    print(
        "[DEPRECATED] tools/build/patch_libobj.py 已废弃并停用：\n"
        "  - 原地修改 libObj.so .dynstr 会破坏 .gnu.hash，且当前生产镜像要求保持原厂 libObj.so 不变；\n"
        "  - 如需对 ELF 符号执行无损改名，请改用 tools/build/elf_samehash_rename.py。",
        file=sys.stderr,
    )
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
