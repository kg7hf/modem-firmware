/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * A FreeRTOS image on the M4F (MCU_M4FSS0), started by R5FSS0-0
 * (r5f/m4f_start.cpp).
 *
 *   IRAM   local 0x00000000 192 KiB  vectors, code, read-only data and
 *                                    .data, each where it runs: the R5F
 *                                    copies this part (m4f_iram.bin) there
 *   DRAM   local 0x00030000  64 KiB  .bss and the main stack (start-up and
 *                                    interrupts) at its top
 *   MSRAM  0x70100000       256 KiB  large buffers (.bss.large.*, the audio
 *                                    rings, control's reception table) and
 *                                    the FreeRTOS heap, through the RAT's
 *                                    MSRAM window (1:1); slower than the
 *                                    M4F's own RAMs, so task stacks stay in
 *                                    DRAM.  (The R5F's image keeps
 *                                    0x70080000 - 0x700FFFFF.)
 *
 *   USBDMA 0x70172000        56 KiB  TinyUSB's DMA buffers (.usb_dma), after
 *                                    the xHCI's structures (xhci.cpp)
 *
 * The hand-off block is MSRAM 0x701A0000 (include/m4f_handoff.hpp); MSRAM
 * from 0x701E0000 is the device manager's and must never be written.
 * The R5F zeroes IRAM and DRAM before the copy (their ECC needs every word
 * written once); the start-up zeroes .bss and the MSRAM part.
 */
ENTRY(m4f_reset)

MEMORY
{
    IRAM  (rx)  : ORIGIN = 0x00000000, LENGTH = 192K
    DRAM  (rw)  : ORIGIN = 0x00030000, LENGTH = 64K
    MSRAM (rw)  : ORIGIN = 0x70100000, LENGTH = 256K
    USBDMA (rw) : ORIGIN = 0x70172000, LENGTH = 56K
}

__main_stack_bytes = 4K;
__main_stack_top = ORIGIN(DRAM) + LENGTH(DRAM);

SECTIONS
{
    .vectors : { KEEP(*(.vectors)) } > IRAM

    .text : ALIGN(4)
    {
        *(.text .text.*)
        *(.rodata .rodata.*)
        *(.glue_7) *(.glue_7t) *(.eh_frame) *(.ARM.extab*)
        KEEP(*(.init)) KEEP(*(.fini))
        . = ALIGN(4);
    } > IRAM

    .ARM.exidx : { *(.ARM.exidx*) } > IRAM

    /* C++ static constructors, run by the start-up before main(). */
    .init_array : ALIGN(4)
    {
        __init_array_start = .;
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array))
        __init_array_end = .;
    } > IRAM

    /* Linked and loaded in place: the R5F's copy initializes it. */
    .data : ALIGN(4)
    {
        *(.data .data.*)
        . = ALIGN(4);
    } > IRAM

    /* TinyUSB's DMA buffers (usb/tusb_platform_config.h), beside the xHCI's
     * structures at 0x70140000 (xhci.cpp); no 64 KiB boundary inside. */
    .usb_dma (NOLOAD) : ALIGN(64)
    {
        __usb_dma_start__ = .;
        *(.usb_dma .usb_dma.*)
        . = ALIGN(4);
        __usb_dma_end__ = .;
    } > USBDMA

    /* Before .bss: the first rule that matches an input section takes it. */
    .msram_bss (NOLOAD) : ALIGN(8)
    {
        __msram_bss_start__ = .;
        *(.bss.large.*)
        *(.bss.msram.*)
        *usb_audio_host.c.obj(.bss .bss.*)   /* the audio rings (uac_rx_ring, xTransmitRing) */
        *(.bss.*10receptionsE)               /* control's reception table */
        . = ALIGN(4);
        __msram_bss_end__ = .;
    } > MSRAM

    .bss (NOLOAD) : ALIGN(4)
    {
        __bss_start__ = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end__ = .;
    } > DRAM

    .main_stack (NOLOAD) : ALIGN(8)
    {
        . = . + __main_stack_bytes;
    } > DRAM
    ASSERT(ADDR(.main_stack) + SIZEOF(.main_stack) <= __main_stack_top, "the main stack fits the DRAM")

    end = __bss_end__;   /* newlib's sbrk: no heap of its own is used */

    /DISCARD/ : { *(.comment) *(.note*) }
}
