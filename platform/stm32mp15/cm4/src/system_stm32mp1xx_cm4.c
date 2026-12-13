/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Cortex-M4 system start-up (CMSIS convention).
 *
 * The A7 has already set up the clock tree (the M4 runs from PLL3 P) and
 * written the frequency into the boot hand-off block.  The M4 does not
 * change clocks.
 */

#include <stdint.h>

#include "stm32mp1xx.h"
#include "memory_map.h"
#include "m4_handoff.h"

/* Fallback if the hand-off block is missing: the HSI. */
uint32_t SystemCoreClock = 64000000UL;

/*-----------------------------------------------------------*/

void SystemCoreClockUpdate( void )
{
    const M4Handoff_t * pxHandoff = ( const M4Handoff_t * ) mmSHARED_M4;

    if( ( pxHandoff->magic == m4hoMAGIC ) && ( pxHandoff->mcu_hz != 0UL ) )
    {
        SystemCoreClock = pxHandoff->mcu_hz;
    }
}
/*-----------------------------------------------------------*/

void SystemInit( void )
{
    /* Full access to the FPU (CP10, CP11). */
    SCB->CPACR |= ( 3UL << ( 10U * 2U ) ) | ( 3UL << ( 11U * 2U ) );
    __DSB();
    __ISB();

    /* Vector table at the start of RETRAM. */
    SCB->VTOR = 0UL;

    SystemCoreClockUpdate();
}
/*-----------------------------------------------------------*/
