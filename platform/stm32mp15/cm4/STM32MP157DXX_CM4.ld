/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Cortex-M4 image: the time-critical code in RETRAM, the rest of the code
 * in MCU SRAM2, data in MCU SRAM1 (platform/stm32mp15/include/memory_map.h).
 *
 * RETRAM holds what the radio's audio depends on: the vectors, the FreeRTOS
 * kernel, the USB host stack's transfer path (core, EHCI, FIFOs), the USB
 * audio host, and the C and compiler run-time support they call.  Everything
 * else (the PC link (USB device), the radio's CI-V control, the serial and
 * hub host classes, os-frameworks and the watchdog feeder, the log, start-up)
 * runs from SRAM2.  A new file goes to SRAM2 unless it is listed here.
 *
 * RETRAM also takes code that is not time-critical once SRAM2 is full: so
 * far FatFs, the ALE station's settings record (services/ale_station/
 * settings.cpp) and the radio-setup selection (radio_select_service.cpp).  Move the smallest object outside the audio path that
 * brings SRAM2 back under its size, and list it here.  Calls between the two
 * regions go through the linker's long-branch stubs.
 *
 * The A7 copies both parts before releasing the M4: cm4.bin into RETRAM
 * (the M4 boots from its address 0) and cm4_sram2.bin (SRAM2's code and
 * .data's load image) into SRAM2.  Reset_Handler then copies .data to SRAM1
 * and clears .bss.
 */

ENTRY( Reset_Handler )

/* SRAM1 is linked at its 0x30000000 alias, not at 0x10000000.  The M4 can
 * use either (Linux mlahb dma-ranges map both), but bus masters on the
 * system side, such as the USB host controller (EHCI), reach MCU SRAM only
 * through 0x30000000.  TinyUSB passes buffer and descriptor addresses
 * straight to the EHCI, so the M4's data must live at addresses the EHCI
 * can use: at 0x10000000 the EHCI halted with a Host System Error.
 *
 * SRAM2 holds code, so it is linked at the 0x10000000 alias: the M4's code
 * region, fetched over its I-code and D-code buses like RETRAM.  Nothing in
 * it is handed to a DMA master. */
/* USB_DMA: the top 32 KB of SYSRAM, for buffers the USB host controller
 * reads and writes by DMA (TinyUSB's CFG_TUH_MEM_SECTION, ".usb_dma").  The
 * EHCI cannot reach MCU SRAM; see platform/stm32mp15/include/memory_map.h. */
MEMORY
{
    RETRAM (rx)  : ORIGIN = 0x00000000, LENGTH = 64K
    SRAM2  (rx)  : ORIGIN = 0x10020000, LENGTH = 128K
    SRAM1  (rw)  : ORIGIN = 0x30000000, LENGTH = 128K
    SRAM4  (rw)  : ORIGIN = 0x30050000, LENGTH = 64K
    USB_DMA (rw) : ORIGIN = 0x2FFF8000, LENGTH = 32K
}

/* Main stack (handlers, and main() before the scheduler starts) at the top
 * of SRAM1. */
_estack = ORIGIN( SRAM1 ) + LENGTH( SRAM1 );
_main_stack_size = 0x1000;

SECTIONS
{
    .isr_vector :
    {
        . = ALIGN( 4 );
        KEEP( *( .isr_vector ) )
        . = ALIGN( 4 );
    } > RETRAM

    /* The time-critical code and its read-only data. */
    .text :
    {
        . = ALIGN( 4 );
        *libfreertos_cm4.a:*( .text .text.* .rodata .rodata.* )
        *libcm4_tinyusb.a:usbh.c.obj( .text .text.* .rodata .rodata.* )
        *libcm4_tinyusb.a:ehci_fixed.c.obj( .text .text.* .rodata .rodata.* )
        *libcm4_tinyusb.a:hcd_stm32mp1_ehci.c.obj( .text .text.* .rodata .rodata.* )
        *libcm4_tinyusb.a:tusb_fifo.c.obj( .text .text.* .rodata .rodata.* )
        *libcm4_tinyusb.a:tusb.c.obj( .text .text.* .rodata .rodata.* )
        *usb_audio_host.c.obj( .text .text.* .rodata .rodata.* )
        *usb_host.cpp.obj( .text .text.* .rodata .rodata.* )
        /* FatFs: there is no room left in SRAM2 (not time-critical). */
        *ff.c.obj( .text .text.* .rodata .rodata.* )
        *ffunicode.c.obj( .text .text.* .rodata .rodata.* )
        *fatfs_disk.c.obj( .text .text.* .rodata .rodata.* )
        /* The ALE station's settings record, for the same reason: with the
         * modem core's version and capabilities answers SRAM2 was 160 bytes
         * short.  It runs on a settings read, an Apply and at start, never
         * in the audio path. */
        *ale_station/settings.cpp.obj( .text .text.* .rodata .rodata.* )
        /* The radio-setup selection, for the same reason: with the radio's
         * receive forwarder in its own task SRAM2 was 340 bytes short.  It
         * runs when a serial port mounts or the setup is applied, never in
         * the audio path. */
        *radio_select_service.cpp.obj( .text .text.* .rodata .rodata.* )
        /* The ALE1 radio-setup operations (ReadRadio, ApplyRadio), for the
         * same reason: with a Scan hold queued for the channel being tuned
         * SRAM2 was 896 bytes short.  They run on those requests only,
         * never in the audio path. */
        *ale_station/endpoint_radio.cpp.obj( .text .text.* .rodata .rodata.* )
        *libgcc.a:*( .text .text.* .rodata .rodata.* )
        *libc_nano.a:*( .text .text.* .rodata .rodata.* )
        *libg_nano.a:*( .text .text.* .rodata .rodata.* )
        *( .glue_7 ) *( .glue_7t ) *( .eh_frame )
        KEEP( *( .init ) ) KEEP( *( .fini ) )
        . = ALIGN( 4 );
    } > RETRAM

    .ARM.exidx :
    {
        *( .ARM.exidx* )
    } > RETRAM

    /* C++ static constructors, run by Reset_Handler before main(). */
    .init_array : ALIGN( 4 )
    {
        __init_array_start = .;
        KEEP( *( SORT( .init_array.* ) ) )
        KEEP( *( .init_array ) )
        __init_array_end = .;
    } > RETRAM

    _image_end = .;

    /* Everything else. */
    .text_sram2 :
    {
        . = ALIGN( 4 );
        *( .text .text.* )
        *( .rodata .rodata.* )
        . = ALIGN( 4 );
    } > SRAM2

    _sidata = LOADADDR( .data );

    .data :
    {
        . = ALIGN( 4 );
        _sdata = .;
        *( .data .data.* )
        . = ALIGN( 4 );
        _edata = .;
    } > SRAM1 AT > SRAM2

    _sram2_image_end = LOADADDR( .data ) + SIZEOF( .data );

    /* Large buffers (.bss.large.*, e.g. the PC link's 16 KB frame buffer)
     * go to SRAM4.  Not zeroed: their owners initialise what they use. */
    .large_bss ( NOLOAD ) :
    {
        . = ALIGN( 4 );
        *( .bss.large.* )
        . = ALIGN( 4 );
    } > SRAM4

    .bss ( NOLOAD ) :
    {
        . = ALIGN( 4 );
        _sbss = .;
        *( .bss .bss.* )
        *( COMMON )
        . = ALIGN( 4 );
        _ebss = .;
    } > SRAM1

    .usb_dma ( NOLOAD ) :
    {
        . = ALIGN( 4096 );
        _susb_dma = .;
        *( .usb_dma .usb_dma.* )
        . = ALIGN( 4 );
        _eusb_dma = .;
    } > USB_DMA

    ASSERT( _ebss + _main_stack_size <= _estack, "M4: no room left for the main stack in SRAM1" )
}
