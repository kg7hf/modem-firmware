/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The M4F probe: everything in the M4F's IRAM (local 0x00000000, 192 KiB),
 * the stack at the top of its DRAM (local 0x00030000 - 0x0003FFFF; the
 * mailbox is the DRAM's first bytes).  No initialized data or .bss: the
 * R5F copies the image and zeroes both RAMs (their ECC needs every word
 * written once) before releasing the core.
 */
ENTRY(m4f_main)

MEMORY
{
    IRAM (rx)  : ORIGIN = 0x00000000, LENGTH = 192K
}

__m4f_stack_top = 0x00040000;

SECTIONS
{
    .vectors : { KEEP(*(.vectors)) } > IRAM
    .text : { *(.text .text.*) *(.rodata .rodata.*) } > IRAM
    .data : { *(.data .data.*) *(.bss .bss.*) *(COMMON) } > IRAM
    ASSERT(SIZEOF(.data) == 0, "the M4F probe has no initialized data or .bss")
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*) }
}
