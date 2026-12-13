/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The self-test on R5FSS0-0: the vectors in the core's ATCM at 0, everything
 * else in on-chip MSRAM.
 *
 * TI's UART bootloader occupies MSRAM 0x70000000-0x7007FFFF while it loads
 * the image, so the image starts at 0x70080000 (the window TI's no-RTOS
 * examples for this core use, and the one the bring-up project proved).
 * The last 128 KiB of MSRAM (0x701E0000-0x701FFFFF) belongs to the device
 * manager's firmware at run time: never touch it.
 * Each section is linked where it runs: the bootloader copies it there.
 */
ENTRY(r5f_vectors)

MEMORY
{
    ATCM  (rx)  : ORIGIN = 0x00000000, LENGTH = 64
    MSRAM (rwx) : ORIGIN = 0x70080000, LENGTH = 256K
}

STACK_SVC = 16K;
STACK_OTHER = 1K;   /* each of FIQ, IRQ, abort, undefined */

SECTIONS
{
    .vectors : ALIGN(8)
    {
        KEEP(*(.vectors))
    } > ATCM

    .text : ALIGN(8)
    {
        __image_start = .;
        *(.text.r5f_reset)
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
        __init_array_start = .;
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array))
        __init_array_end = .;
        . = ALIGN(8);
    } > MSRAM

    .data : ALIGN(8)
    {
        *(.data .data.*)
        . = ALIGN(8);
    } > MSRAM

    .bss (NOLOAD) : ALIGN(8)
    {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(8);
        __bss_end = .;
    } > MSRAM

    .stack (NOLOAD) : ALIGN(8)
    {
        . += STACK_OTHER; __stack_fiq_top = .;
        . += STACK_OTHER; __stack_irq_top = .;
        . += STACK_OTHER; __stack_abt_top = .;
        . += STACK_OTHER; __stack_und_top = .;
        . += STACK_SVC;   __stack_svc_top = .;
        __image_end = .;
    } > MSRAM

    /DISCARD/ :
    {
        *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*)
    }
}
