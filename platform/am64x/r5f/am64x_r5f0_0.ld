/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * A FreeRTOS image on R5FSS0-0, the boot core.
 *
 *   ATCM   0x00000000          the vectors
 *   MSRAM  0x70080000 512 KiB  code, read-only data, initialized data, the
 *                              exception-mode stacks (TI's bootloader holds
 *                              0x70000000 - 0x7007FFFF while it loads).
 *                              Above it, MSRAM belongs to others: the M4F's
 *                              data 0x70100000 (256 KiB, m4f/am64x_m4f.ld),
 *                              USB0's DMA 0x70140000 (m4f/xhci.cpp), the
 *                              modem links 0x70180000 (src/links.cpp), the
 *                              M4F hand-off 0x701A0000, the device manager
 *                              0x701E0000
 *   DDR    0x80000000 256 MiB  .bss and the FreeRTOS heap (cached); the
 *                              modem's large buffers (.bss.ext_ram) too
 *
 * Each section is linked where it runs: TI's bootloader copies it there.
 * .bss is zeroed by the start-up code, so it is not in the image.
 */
ENTRY(r5f_vectors)

MEMORY
{
    ATCM  (rx)  : ORIGIN = 0x00000000, LENGTH = 64
    MSRAM (rwx) : ORIGIN = 0x70080000, LENGTH = 512K
    DDR   (rw)  : ORIGIN = 0x80000000, LENGTH = 256M
}

STACK_SVC = 16K;   /* main() before the scheduler, and every interrupt */
STACK_OTHER = 1K;  /* FIQ, IRQ (only the port's entry), abort, undefined */

SECTIONS
{
    .vectors : ALIGN(8) { KEEP(*(.vectors)) } > ATCM

    .text : ALIGN(8)
    {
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

    .ARM.exidx : { *(.ARM.exidx*) } > MSRAM

    .data : ALIGN(8) { *(.data .data.*) . = ALIGN(8); } > MSRAM

    .stack (NOLOAD) : ALIGN(8)
    {
        . += STACK_OTHER; __stack_fiq_top = .;
        . += STACK_OTHER; __stack_irq_top = .;
        . += STACK_OTHER; __stack_abt_top = .;
        . += STACK_OTHER; __stack_und_top = .;
        . += STACK_SVC;   __stack_svc_top = .;
    } > MSRAM

    .bss (NOLOAD) : ALIGN(8)
    {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(8);
        __bss_end = .;
    } > DDR

    /DISCARD/ : { *(.ARM.extab*) *(.comment) *(.note*) }
}
