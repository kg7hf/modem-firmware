/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * i.MX RT1176 Cortex-M4 image: the time-critical code in the M4's ITCM,
 * the rest of the code in OCRAM2, data in its DTCM, large buffers and the
 * USB DMA area in OCRAM1 (include/memory_map.h). The M7 copies both code
 * parts before releasing the M4 (cm7/m4_start.c): cm4_itcm.bin into the
 * ITCM (the M4 boots from its base) and cm4_ocram.bin (OCRAM2's code and
 * .data's load image) into OCRAM2. Reset_Handler then copies .data to the
 * DTCM and clears .bss.
 *
 * The ITCM holds what the radio's audio and the USB stacks depend on: the
 * vectors, the FreeRTOS kernel, TinyUSB, the USB audio host and the USB
 * services, and the C and compiler run-time support they call. Everything
 * else (the control role, the ALE station, os-frameworks, the radio's CI-V
 * control, start-up) runs from OCRAM2. A new file goes to OCRAM2 unless it
 * is listed here.
 *
 * The USB controllers cannot reach the M4's TCM, so everything they reach
 * by DMA is in ".usb_dma" (TinyUSB's memory sections) in OCRAM1. The M4
 * runs with its caches off: no cache maintenance.
 */

ENTRY( Reset_Handler )

MEMORY
{
    ITCM ( rx )     : ORIGIN = 0x1FFE0000, LENGTH = 128K
    DTCM ( rw )     : ORIGIN = 0x20000000, LENGTH = 128K
    USB_DMA ( rw )  : ORIGIN = 0x20250000, LENGTH = 64K
    LARGE ( rw )    : ORIGIN = 0x20260000, LENGTH = 384K
    OCRAM2 ( rx )   : ORIGIN = 0x202C0000, LENGTH = 512K
}

_estack = ORIGIN( DTCM ) + LENGTH( DTCM );
_main_stack_size = 0x1000;

SECTIONS
{
    .isr_vector :
    {
        KEEP( *( .isr_vector ) )
    } > ITCM

    /* The time-critical code and its read-only data. */
    .text :
    {
        . = ALIGN( 4 );
        /* Start-up and the fault report: they must run whatever else fails. */
        *startup_mimxrt1176.c.obj( .text .text.* .rodata .rodata.* )
        *system_mimxrt1176_cm4.c.obj( .text .text.* .rodata .rodata.* )
        *m4_fault.c.obj( .text .text.* .rodata .rodata.* )
        *libfreertos_cm4.a:*( .text .text.* .rodata .rodata.* )
        *libcm4_tinyusb.a:*( .text .text.* .rodata .rodata.* )
        *usb_audio_host.c.obj( .text .text.* .rodata .rodata.* )
        *usb_host.cpp.obj( .text .text.* .rodata .rodata.* )
        *usb_device.cpp.obj( .text .text.* .rodata .rodata.* )
        *usb_port.cpp.obj( .text .text.* .rodata .rodata.* )
        *m4_log.c.obj( .text .text.* .rodata .rodata.* )
        *libgcc.a:*( .text .text.* .rodata .rodata.* )
        *libc_nano.a:*( .text .text.* .rodata .rodata.* )
        *libg_nano.a:*( .text .text.* .rodata .rodata.* )
        *( .glue_7 ) *( .glue_7t ) *( .eh_frame )
        KEEP( *( .init ) ) KEEP( *( .fini ) )
        . = ALIGN( 4 );
    } > ITCM

    .ARM.exidx :
    {
        *( .ARM.exidx* )
    } > ITCM

    /* C++ static constructors, run by Reset_Handler before main(). */
    .init_array : ALIGN( 4 )
    {
        __init_array_start = .;
        KEEP( *( SORT( .init_array.* ) ) )
        KEEP( *( .init_array ) )
        __init_array_end = .;
    } > ITCM

    /* Everything else. */
    .text_ocram :
    {
        . = ALIGN( 4 );
        *( .text .text.* )
        *( .rodata .rodata.* )
        . = ALIGN( 4 );
    } > OCRAM2

    _sidata = LOADADDR( .data );

    .data :
    {
        . = ALIGN( 4 );
        _sdata = .;
        *( .data .data.* )
        . = ALIGN( 4 );
        _edata = .;
    } > DTCM AT > OCRAM2

    /* Large buffers (.bss.large.*, e.g. the PC link's frame buffer, and the
     * USB audio receive ring). Not zeroed: their owners initialise what they
     * use. */
    .large_bss ( NOLOAD ) :
    {
        . = ALIGN( 4 );
        *( .bss.large.* )
        *( .bss.uac_rx_ring )
        . = ALIGN( 4 );
    } > LARGE

    .bss ( NOLOAD ) :
    {
        . = ALIGN( 4 );
        _sbss = .;
        *( .bss .bss.* )
        *( COMMON )
        . = ALIGN( 4 );
        _ebss = .;
    } > DTCM

    /* Zeroed by the start-up code, like .bss. */
    .usb_dma ( NOLOAD ) :
    {
        . = ALIGN( 4096 );
        _susb_dma = .;
        *( .usb_dma .usb_dma.* )
        . = ALIGN( 4 );
        _eusb_dma = .;
    } > USB_DMA

    ASSERT( _ebss + _main_stack_size <= _estack, "M4: no room left for the main stack in the DTCM" )
}
