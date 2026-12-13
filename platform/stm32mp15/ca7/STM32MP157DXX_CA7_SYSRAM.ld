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
 * Linker script for running from SYSRAM (256 KB at 0x2FFC0000), with no DDR.
 *
 * The image starts at 0x2FFC2500, the address the boot ROM uses for the
 * first-stage image (a 256-byte STM32 header at 0x2FFC2400 precedes it), so
 * the same link works when loaded by a debugger and, later, by the boot ROM.
 */

ENTRY( Reset_Handler )

/* The top 32 KB of SYSRAM (0x2FFF8000-0x2FFFFFFF) is not ours: it is the
 * M4's USB host DMA area (platform/stm32mp15/include/memory_map.h, mmUSB_DMA_*).
 *
 * The MMU translation table (16 KB, 16 KB aligned) has its own fixed place
 * just below it, at 0x2FFF4000, which is aligned already.  After .bss it
 * cost up to 16 KB of alignment padding, and the padding jumped whenever
 * the image crossed a 16 KB boundary. */
MEMORY
{
    SYSRAM ( rwx )   : ORIGIN = 0x2FFC2500, LENGTH = 0x2FFF4000 - 0x2FFC2500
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
    } > SYSRAM

    .rodata : ALIGN( 4 )
    {
        *( .rodata .rodata.* )
    } > SYSRAM

    .ARM.extab : ALIGN( 4 )
    {
        *( .ARM.extab* .gnu.linkonce.armextab.* )
    } > SYSRAM

    .ARM.exidx : ALIGN( 4 )
    {
        __exidx_start = .;
        *( .ARM.exidx* .gnu.linkonce.armexidx.* )
        __exidx_end = .;
    } > SYSRAM

    .init_array : ALIGN( 4 )
    {
        __init_array_start = .;
        KEEP( *( SORT( .init_array.* ) ) )
        KEEP( *( .init_array ) )
        __init_array_end = .;
    } > SYSRAM

    .data : ALIGN( 8 )
    {
        *( .data .data.* )
    } > SYSRAM

    .bss ( NOLOAD ) : ALIGN( 8 )
    {
        __bss_start__ = .;
        *( .bss .bss.* )
        *( COMMON )
        . = ALIGN( 4 );
        __bss_end__ = .;
    } > SYSRAM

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
    } > SYSRAM

    __image_end__ = .;
    end = .;
    _end = .;

    /* Zeroed by the MMU set-up code, not by the start-up code. */
    .mmu_table ( NOLOAD ) : ALIGN( 16384 )
    {
        *( .mmu_table )
    } > MMU_TABLE
}
