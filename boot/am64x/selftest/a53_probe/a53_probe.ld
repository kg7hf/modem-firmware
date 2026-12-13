/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The A53 probe in MSRAM 0x70160000 - 0x7017FFFF: code, its translation
 * tables and .bss, the stack at the top.  The R5F copies the image there
 * (an uncached window on its side) and sets the boot vector to its start.
 * The mailbox is at 0x70150000; the device manager's 0x701E0000 and up is
 * not touched.
 */
ENTRY(a53_entry)

MEMORY
{
    MSRAM (rwx) : ORIGIN = 0x70160000, LENGTH = 128K
}

__a53_stack_top = 0x70180000;

SECTIONS
{
    .text : { *(.text.entry) *(.text .text.*) *(.rodata .rodata.*) } > MSRAM
    .data : { *(.data .data.*) } > MSRAM
    .bss (NOLOAD) : ALIGN(4096) { *(.bss .bss.*) *(COMMON) } > MSRAM
    ASSERT(SIZEOF(.data) == 0, "the A53 probe has no initialized data")
    ASSERT(. <= 0x70178000, "keep 32 KiB for the stack")
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
