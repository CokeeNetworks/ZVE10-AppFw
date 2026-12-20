/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ZV-E10 净室色彩管道 LIRO Hook 链接脚本
 * 静态加载基址: 0x64724000（位于 av-cam.bin 与 zvp_craw 区间之后）
 */
OUTPUT_FORMAT("elf32-littlearm")
OUTPUT_ARCH(arm)
ENTRY(zvp_color_header)

MEMORY
{
    CODE (rwx) : ORIGIN = 0x64724000, LENGTH = 0x4000
}

SECTIONS
{
    . = ORIGIN(CODE);

    .header : ALIGN(4)
    {
        KEEP(*(.header))
        KEEP(*(.header.*))
    } > CODE

    .text : ALIGN(4)
    {
        *(.text)
        *(.text.*)
        *(.rodata)
        *(.rodata.*)
    } > CODE

    .data : ALIGN(4)
    {
        *(.data)
        *(.data.*)
    } > CODE

    .bss (NOLOAD) : ALIGN(4)
    {
        *(.bss)
        *(.bss.*)
        *(COMMON)
    } > CODE

    /DISCARD/ :
    {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment*)
        *(.note*)
    }
}
