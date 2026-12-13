/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later AND MIT
 * Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
 * The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.
 */

/*
 * MMU set-up for Cortex-A7 core 0: a flat identity map with 1 MB sections.
 *
 * Virtual addresses equal physical addresses.  The map only sets memory
 * types:
 *
 *   SYSRAM (and DDR when initialised)  Normal, write-back cached
 *   MCU SRAM1-4, RETRAM                Normal, uncached (shared with the M4)
 *   Peripherals, GIC                   Device, never executable
 *   Everything else                    Unmapped: any access faults
 *
 * The first 1 MB (boot ROM) is deliberately unmapped so that a NULL pointer
 * dereference or a jump through a NULL function pointer faults.
 *
 * With the MMU off, every data access on ARMv7-A is strongly ordered: no
 * data cache, and unaligned accesses fault.  Measured on this board, that is
 * 7-17x slower for DSP-style loops even in on-chip SRAM, so the MMU stays on.
 */

#include <stdint.h>

#include "stm32mp1xx.h"
#include "board.h"

#define mmuSECTION              ( 0x2UL )
#define mmuB                    ( 1UL << 2 )
#define mmuC                    ( 1UL << 3 )
#define mmuXN                   ( 1UL << 4 )
#define mmuAP_FULL_ACCESS       ( 3UL << 10 )
#define mmuTEX( x )             ( ( uint32_t ) ( x ) << 12 )
#define mmuS                    ( 1UL << 16 )

/* Normal memory, outer and inner write-back write-allocate, shareable. */
#define mmuNORMAL_CACHED        ( mmuSECTION | mmuTEX( 1 ) | mmuC | mmuB | mmuS | mmuAP_FULL_ACCESS )
/* Normal memory, non-cacheable, shareable. */
#define mmuNORMAL_UNCACHED      ( mmuSECTION | mmuTEX( 1 ) | mmuS | mmuAP_FULL_ACCESS )
/* Shareable device memory, never executable. */
#define mmuDEVICE               ( mmuSECTION | mmuB | mmuXN | mmuAP_FULL_ACCESS )

#define mmuSECTION_SIZE         ( 0x100000UL )
#define mmuNUM_SECTIONS         ( 4096UL )

/* TTBR0 walk attributes: inner shareable, inner and outer write-back
 * write-allocate (IRGN = 0b01, RGN = 0b01, S = 1, NOS = 1). */
#define mmuTTBR0_ATTRIBUTES     ( 0x6AUL )

/* ACTLR.SMP must be set before the caches and MMU are enabled on Cortex-A7. */
#define mmuACTLR_SMP            ( 1UL << 6 )

#define mmuSCTLR_M              ( 1UL << 0 )
#define mmuSCTLR_C              ( 1UL << 2 )
#define mmuSCTLR_Z              ( 1UL << 11 )
#define mmuSCTLR_I              ( 1UL << 12 )

/* Memory map. */
#define mmuSYSRAM_BASE          0x2FFC0000UL
#define mmuMCUSRAM_BASE         0x30000000UL
#define mmuRETRAM_BASE          0x38000000UL
#define mmuPERIPHERAL_BASE      0x40000000UL /* to 0x5FFFFFFF */
#define mmuDDR_BASE             0xC0000000UL

/* 16 KB aligned; unmapped entries are 0 (translation fault). */
static uint32_t ulTranslationTable[ mmuNUM_SECTIONS ] __attribute__( ( aligned( 16384 ), section( ".mmu_table" ) ) );

/*-----------------------------------------------------------*/

static void prvMapSections( uint32_t ulBase,
                            uint32_t ulSizeMB,
                            uint32_t ulAttributes )
{
    uint32_t ulSection = ulBase >> 20;
    uint32_t ulIndex;

    for( ulIndex = 0; ulIndex < ulSizeMB; ulIndex++ )
    {
        ulTranslationTable[ ulSection + ulIndex ] = ( ( ulSection + ulIndex ) << 20 ) | ulAttributes;
    }
}
/*-----------------------------------------------------------*/

void vMMUInit( void )
{
    uint32_t ulIndex;

    for( ulIndex = 0; ulIndex < mmuNUM_SECTIONS; ulIndex++ )
    {
        ulTranslationTable[ ulIndex ] = 0;
    }

    /* Keep board/stm32mp157d-dk1/debug/a7_memory_map.gdb in step with the ranges mapped below.  A
     * debugger read of an unmapped address wedges the A7 until a power
     * cycle. */

    /* The 1 MB section at 0x2FF00000 covers all of SYSRAM (0x2FFC0000). */
    prvMapSections( mmuSYSRAM_BASE & ~( mmuSECTION_SIZE - 1UL ), 1, mmuNORMAL_CACHED );

    /* Shared with the Cortex-M4, which is not coherent with the A7 caches. */
    prvMapSections( mmuMCUSRAM_BASE, 1, mmuNORMAL_UNCACHED | mmuXN );
    prvMapSections( mmuRETRAM_BASE, 1, mmuNORMAL_UNCACHED | mmuXN );

    /* Peripherals 0x40000000-0x5FFFFFFF, and the GIC. */
    prvMapSections( mmuPERIPHERAL_BASE, 512, mmuDEVICE );
    prvMapSections( GIC_BASE & ~( mmuSECTION_SIZE - 1UL ), 1, mmuDEVICE );

    #ifdef boardDDR_IS_INITIALISED
        /* Only when an earlier stage set up the DDR controller: speculative
         * accesses to an uninitialised controller can lock up the bus. */
        prvMapSections( mmuDDR_BASE, 512, mmuNORMAL_CACHED );
    #endif

    __DSB();

    /* SMP bit first, as Cortex-A7 requires. */
    __set_ACTLR( __get_ACTLR() | mmuACTLR_SMP );
    __ISB();

    boardSET_TTBCR( 0UL ); /* TTBR0 only, short descriptors. */
    __set_TTBR0( ( uint32_t ) ulTranslationTable | mmuTTBR0_ATTRIBUTES );
    __set_DACR( 0x55555555UL ); /* All domains client. */
    __set_TLBIALL( 0UL );
    __set_ICIALLU( 0UL );
    __set_BPIALL( 0UL );
    __DSB();
    __ISB();

    __set_SCTLR( __get_SCTLR() | mmuSCTLR_M | mmuSCTLR_C | mmuSCTLR_I | mmuSCTLR_Z );
    __ISB();
}
/*-----------------------------------------------------------*/

void vMMUMapDDR( uint32_t ulSizeMB,
                 int xCached )
{
    /* The table walk is cached (TTBR0 attributes), so the new entries are
     * visible to it after a DSB; then drop any stale (fault) entries from
     * the TLB.  No TLB entry can exist for DDR yet: it was unmapped. */
    prvMapSections( mmuDDR_BASE, ulSizeMB, ( xCached != 0 ) ? mmuNORMAL_CACHED : ( mmuNORMAL_UNCACHED | mmuXN ) );
    __DSB();
    __set_TLBIALL( 0UL );
    __set_BPIALL( 0UL );
    __DSB();
    __ISB();
}
/*-----------------------------------------------------------*/
