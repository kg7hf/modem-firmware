/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later AND MIT
 * Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
 * The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.
 */

/*
 * STM32MP157 Cortex-A7 firmware, derived from the FreeRTOS
 * CORTEX_A7_STM32MP157_DK_GCC community demo (MIT).
 */

/*
 * Linker script for stage 2: running from DDR (512 MB at 0xC0000000).
 *
 * Stage 1 (boot/stm32mp15/fsbl) brings up the DDR, copies this image to its load
 * address and jumps to Reset_Handler.  Code, data, .bss and the stacks are in
 * DDR, which stage 2 maps cached (boardDDR_IS_INITIALISED).  SYSRAM keeps the
 * MMU translation table at its fixed place (as in the SYSRAM script), the
 * M4's USB DMA area at the top, and room for fast code and data later.
 *
 * The image starts at the bottom of the DDR.  Only loadable sections go in
 * DDR so far: a section placed in SYSRAM with file contents would make the
 * objcopy binary span both (boot/stm32mp15/tools/make_stage2.py refuses that).
 *
 * The top 1 MiB of the DDR is not ours: stage 1 leaves the M4 image there
 * (platform/stm32mp15/include/m4_image.h, m4imgSTAGING).
 */

ENTRY( Reset_Handler )

MEMORY
{
    DDR ( rwx )      : ORIGIN = 0xC0000000, LENGTH = 511M
    MMU_TABLE ( rw ) : ORIGIN = 0x2FFF4000, LENGTH = 16K
}

/* Exception mode stacks. */
__fiq_stack_size = 0x400;
__irq_stack_size = 0x400;
__abt_stack_size = 0x400;
__und_stack_size = 0x400;
__sys_stack_size = 0x1000;
__svc_stack_size = 0x2000;

SECTIONS
{
    .text :
    {
        __image_start__ = .;
        KEEP( *( .vectors ) )
        *( .text.Reset_Handler )
        *( .text .text.* )
        *( .glue_7 .glue_7t .vfp11_veneer .v4_bx )
    } > DDR

    .rodata : ALIGN( 4 )
    {
        *( .rodata .rodata.* )
    } > DDR

    .ARM.extab : ALIGN( 4 )
    {
        *( .ARM.extab* .gnu.linkonce.armextab.* )
    } > DDR

    .ARM.exidx : ALIGN( 4 )
    {
        __exidx_start = .;
        *( .ARM.exidx* .gnu.linkonce.armexidx.* )
        __exidx_end = .;
    } > DDR

    .init_array : ALIGN( 4 )
    {
        __init_array_start = .;
        KEEP( *( SORT( .init_array.* ) ) )
        KEEP( *( .init_array ) )
        __init_array_end = .;
    } > DDR

    .data : ALIGN( 8 )
    {
        *( .data .data.* )
    } > DDR

    .bss ( NOLOAD ) : ALIGN( 8 )
    {
        __bss_start__ = .;
        *( .bss .bss.* )
        *( COMMON )
        . = ALIGN( 4 );
        __bss_end__ = .;
    } > DDR

    .stacks ( NOLOAD ) : ALIGN( 8 )
    {
        . += __fiq_stack_size;
        __fiq_stack_top = .;
        . += __irq_stack_size;
        __irq_stack_top = .;
        . += __abt_stack_size;
        __abt_stack_top = .;
        . += __und_stack_size;
        __und_stack_top = .;
        . += __sys_stack_size;
        __sys_stack_top = .;
        . += __svc_stack_size;
        __svc_stack_top = .;
    } > DDR

    __image_end__ = .;
    end = .;
    _end = .;

    /* Zeroed by the MMU set-up code, not by the start-up code. */
    .mmu_table ( NOLOAD ) : ALIGN( 16384 )
    {
        *( .mmu_table )
    } > MMU_TABLE
}
