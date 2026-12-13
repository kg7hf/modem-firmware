/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * i.MX RT1176 Cortex-M7 image: executes in place from FlexSPI NOR flash,
 * data and stacks in the M7's DTCM.
 *
 *   0x30000000  FLASH   16 MB (the EVK's flash): boot header, vectors, code,
 *                       read-only data, .data's initial values
 *   0x00000000  ITCM    256 KB (FlexRAM default split), unused for now
 *   0x20000000  DTCM    256 KB: .data, .bss, FreeRTOS heap, main stack
 *   0x20240000  OCRAM1  512 KB, unused for now
 *   0x80000000  SDRAM   64 MB (the EVK's, on the SEMC; sdram_semc.c starts
 *                       it): .bss.ext_ram, large zeroed storage, zeroed by
 *                       sdram_semc.c rather than the start-up code
 *
 * The image starts at the flash base so that its .bin is the flash contents
 * from 0x30000000 (the boot header's offsets are from there).
 */

ENTRY( Reset_Handler )

MEMORY
{
    FLASH ( rx )  : ORIGIN = 0x30000000, LENGTH = 16M
    ITCM ( rwx )  : ORIGIN = 0x00000000, LENGTH = 256K
    DTCM ( rw )   : ORIGIN = 0x20000000, LENGTH = 256K
    OCRAM1 ( rw ) : ORIGIN = 0x20240000, LENGTH = 512K
    SDRAM ( rw )  : ORIGIN = 0x80000000, LENGTH = 64M
}

_estack = ORIGIN( DTCM ) + LENGTH( DTCM );
__flash_start = ORIGIN( FLASH );

SECTIONS
{
    /* Boot header at the ROM's fixed offsets; the gaps are erased flash. */
    .boot_hdr :
    {
        FILL( 0xFF )
        . = 0x400;
        KEEP( *( .boot_hdr.conf ) )
        . = 0x1000;
        KEEP( *( .boot_hdr.ivt ) )
        KEEP( *( .boot_hdr.boot_data ) )
        . = 0x2000;
    } > FLASH

    /* 250 vectors: VTOR needs 1 KB alignment, which 0x30002000 has. */
    .isr_vector :
    {
        KEEP( *( .isr_vector ) )
    } > FLASH

    .text :
    {
        . = ALIGN( 4 );
        *( .text .text.* )
        *( .rodata .rodata.* )
        *( .glue_7 ) *( .glue_7t ) *( .eh_frame )
        KEEP( *( .init ) ) KEEP( *( .fini ) )
        . = ALIGN( 4 );
    } > FLASH

    .ARM.exidx :
    {
        *( .ARM.exidx* )
    } > FLASH

    /* C++ static constructors, run by Reset_Handler before main(). */
    .init_array : ALIGN( 4 )
    {
        __init_array_start = .;
        KEEP( *( SORT( .init_array.* ) ) )
        KEEP( *( .init_array ) )
        __init_array_end = .;
    } > FLASH

    _sidata = LOADADDR( .data );

    .data :
    {
        . = ALIGN( 4 );
        _sdata = .;
        *( .data .data.* )
        . = ALIGN( 4 );
        _edata = .;
    } > DTCM AT > FLASH

    /* What the boot ROM treats as the image: everything stored in flash. */
    __flash_image_size = LOADADDR( .data ) + SIZEOF( .data ) - ORIGIN( FLASH );

    /* Before .bss, so .bss.ext_ram does not match .bss.* there. */
    .ext_ram_bss ( NOLOAD ) : ALIGN( 8 )
    {
        _sext_ram_bss = .;
        *( .bss.ext_ram .bss.ext_ram.* )
        . = ALIGN( 4 );
        _eext_ram_bss = .;
    } > SDRAM

    .bss ( NOLOAD ) :
    {
        . = ALIGN( 4 );
        _sbss = .;
        *( .bss .bss.* )
        *( COMMON )
        . = ALIGN( 4 );
        _ebss = .;
    } > DTCM

    /* The main stack (start-up and interrupts) sits at the top of DTCM. */
    ._stack_reserve ( NOLOAD ) :
    {
        . = ALIGN( 8 );
        . = . + 0x1000;
    } > DTCM
}
