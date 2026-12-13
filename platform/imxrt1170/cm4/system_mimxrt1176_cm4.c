/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Cortex-M4 system start-up for the i.MX RT1176, run by Reset_Handler
 * before .data and .bss are set up (so it touches no globals).
 *
 * The M4 is a secondary core: the M7 starts it, and owns the watchdogs and
 * the clock tree.  This reads the M4's clock back from its clock root.
 */

#include <stdint.h>

#include "chip.h"

#define systemOSC_RC_48M_DIV2_HZ    24000000UL
#define systemOSC_24M_HZ            24000000UL
#define systemOSC_RC_400M_HZ        400000000UL
#define systemOSC_RC_16M_HZ         16000000UL
#define systemSYS_PLL1_HZ           1000000000UL
#define systemSYS_PLL2_HZ           528000000UL
#define systemSYS_PLL3_HZ           480000000UL

#define systemCCM_ROOT_M4           1U

uint32_t SystemCoreClock = systemOSC_RC_400M_HZ;

/* SYS_PLL3's PFD3: 480 MHz x 18 / its fraction (the M7 sets 22, 392.7 MHz). */
static uint32_t prvPll3Pfd3Hz( void )
{
    const uint32_t ulFrac = ( ANADIG_PLL->SYS_PLL3_PFD & ANADIG_PLL_SYS_PLL3_PFD_PFD3_FRAC_MASK ) >> ANADIG_PLL_SYS_PLL3_PFD_PFD3_FRAC_SHIFT;

    return ( ulFrac != 0UL ) ? ( uint32_t ) ( ( ( uint64_t ) systemSYS_PLL3_HZ * 18U ) / ulFrac ) : 0UL;
}

void SystemCoreClockUpdate( void )
{
    const uint32_t ulControl = CCM->CLOCK_ROOT[ systemCCM_ROOT_M4 ].CONTROL;
    const uint32_t ulMux = ( ulControl & CCM_CLOCK_ROOT_CONTROL_MUX_MASK ) >> CCM_CLOCK_ROOT_CONTROL_MUX_SHIFT;
    const uint32_t ulDivider = ( ( ulControl & CCM_CLOCK_ROOT_CONTROL_DIV_MASK ) >> CCM_CLOCK_ROOT_CONTROL_DIV_SHIFT ) + 1UL;
    uint32_t ulSource;

    /* The M4 clock root's sources (reference manual, CCM clock root table). */
    switch( ulMux )
    {
        case 0UL: ulSource = systemOSC_RC_48M_DIV2_HZ; break;
        case 1UL: ulSource = systemOSC_24M_HZ; break;
        case 2UL: ulSource = systemOSC_RC_400M_HZ; break;
        case 3UL: ulSource = systemOSC_RC_16M_HZ; break;
        case 4UL: ulSource = prvPll3Pfd3Hz(); break;
        case 5UL: ulSource = systemSYS_PLL3_HZ; break;
        case 6UL: ulSource = systemSYS_PLL2_HZ; break;
        case 7UL: ulSource = systemSYS_PLL1_HZ / 5UL; break;
        default:  ulSource = 0UL; break;
    }

    SystemCoreClock = ulSource / ulDivider;
}

void SystemInit( void )
{
    extern void ( * const g_vectors[] )( void );

    SCB->CPACR |= ( 3UL << ( 10U * 2U ) ) | ( 3UL << ( 11U * 2U ) );   /* FPU: CP10, CP11 full access */
    SCB->VTOR = ( uint32_t ) g_vectors;
    SysTick->CTRL &= ~SysTick_CTRL_ENABLE_Msk;
    SCB->CCR |= SCB_CCR_DIV_0_TRP_Msk;
    __DSB();
    __ISB();
}
