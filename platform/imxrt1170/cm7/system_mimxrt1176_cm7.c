/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Cortex-M7 system start-up for the i.MX RT1176, run by Reset_Handler
 * before .data and .bss are set up (so it touches no globals).
 *
 * The M7 is the boot core.  It runs at 996 MHz (clock_cm7.c, set at the
 * end of SystemInit); the other clocks stay as the boot ROM set them.  The
 * core clock is read back from the clock root rather than assumed.
 */

#include <stdint.h>

#include "chip.h"

#define systemOSC_RC_48M_DIV2_HZ    24000000UL
#define systemOSC_24M_HZ            24000000UL
#define systemOSC_RC_400M_HZ        400000000UL
#define systemOSC_RC_16M_HZ         16000000UL
#define systemSYS_PLL1_HZ           1000000000UL
#define systemSYS_PLL3_HZ           480000000UL
#define systemXTAL_HZ               24000000UL

#define systemCCM_ROOT_M7           0U
#define systemRTWDOG_UNLOCK         0xD928C520UL

void vClockSetM7Run( void );   /* clock_cm7.c */
void vMpuCm7Init( void );      /* mpu_cm7.c */

uint32_t SystemCoreClock = systemOSC_RC_400M_HZ;

static void prvStopRtwdog( RTWDOG_Type * pxWatchdog )
{
    /* Unlock (32-bit command mode if enabled, else the two 16-bit halves),
     * then clear EN with UPDATE set so it can be configured again later. */
    if( ( pxWatchdog->CS & RTWDOG_CS_CMD32EN_MASK ) != 0UL )
    {
        pxWatchdog->CNT = systemRTWDOG_UNLOCK;
    }
    else
    {
        pxWatchdog->CNT = systemRTWDOG_UNLOCK & 0xFFFFUL;
        pxWatchdog->CNT = systemRTWDOG_UNLOCK >> 16;
    }

    pxWatchdog->TOVAL = 0xFFFFUL;
    pxWatchdog->CS = ( pxWatchdog->CS & ~RTWDOG_CS_EN_MASK ) | RTWDOG_CS_UPDATE_MASK;
}

/* ARM PLL output: 24 MHz / (2 x post divider) x loop divider. */
static uint32_t prvArmPllHz( void )
{
    const uint32_t ulControl = ANADIG_PLL->ARM_PLL_CTRL;
    const uint32_t ulLoop = ( ulControl & ANADIG_PLL_ARM_PLL_CTRL_DIV_SELECT_MASK ) >> ANADIG_PLL_ARM_PLL_CTRL_DIV_SELECT_SHIFT;
    const uint32_t ulPostField = ( ulControl & ANADIG_PLL_ARM_PLL_CTRL_POST_DIV_SEL_MASK ) >> ANADIG_PLL_ARM_PLL_CTRL_POST_DIV_SEL_SHIFT;
    /* Post divider field: 0 = /2, 1 = /4, 2 = /8, 3 = /1. */
    const uint32_t ulPost = ( ulPostField == 3UL ) ? 1UL : ( 1UL << ( ulPostField + 1UL ) );

    return ( systemXTAL_HZ / ( 2UL * ulPost ) ) * ulLoop;
}

void SystemCoreClockUpdate( void )
{
    const uint32_t ulControl = CCM->CLOCK_ROOT[ systemCCM_ROOT_M7 ].CONTROL;
    const uint32_t ulMux = ( ulControl & CCM_CLOCK_ROOT_CONTROL_MUX_MASK ) >> CCM_CLOCK_ROOT_CONTROL_MUX_SHIFT;
    const uint32_t ulDivider = ( ( ulControl & CCM_CLOCK_ROOT_CONTROL_DIV_MASK ) >> CCM_CLOCK_ROOT_CONTROL_DIV_SHIFT ) + 1UL;
    uint32_t ulSource;

    /* The M7 clock root's sources (reference manual, CCM clock root table). */
    switch( ulMux )
    {
        case 0UL: ulSource = systemOSC_RC_48M_DIV2_HZ; break;
        case 1UL: ulSource = systemOSC_24M_HZ; break;
        case 2UL: ulSource = systemOSC_RC_400M_HZ; break;
        case 3UL: ulSource = systemOSC_RC_16M_HZ; break;
        case 4UL: ulSource = prvArmPllHz(); break;
        case 5UL: ulSource = systemSYS_PLL1_HZ; break;
        case 6UL: ulSource = systemSYS_PLL3_HZ; break;
        default:  ulSource = 0UL; break;   /* video PLL: not used */
    }

    SystemCoreClock = ulSource / ulDivider;
}

void SystemInit( void )
{
    extern void ( * const g_vectors[] )( void );

    SCB->CPACR |= ( 3UL << ( 10U * 2U ) ) | ( 3UL << ( 11U * 2U ) );   /* FPU: CP10, CP11 full access */
    SCB->VTOR = ( uint32_t ) g_vectors;

    /* The cycle counter, from here: part of the boot ID (hal_cm7.cpp). */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0UL;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

    /* Stop the watchdogs the boot ROM may have left running.  The board's
     * watchdog policy arms its own later (os-frameworks BasicWatchdog). */
    if( ( WDOG1->WCR & WDOG_WCR_WDE_MASK ) != 0U )
    {
        WDOG1->WCR &= ( uint16_t ) ~WDOG_WCR_WDE_MASK;
    }

    if( ( WDOG2->WCR & WDOG_WCR_WDE_MASK ) != 0U )
    {
        WDOG2->WCR &= ( uint16_t ) ~WDOG_WCR_WDE_MASK;
    }

    prvStopRtwdog( RTWDOG3 );
    prvStopRtwdog( RTWDOG4 );

    /* WDOG1 and WDOG2 also have a power-down counter, on after reset, that
     * resets the chip 16 s later unless it is switched off (write-once). */
    WDOG1->WMCR = 0U;
    WDOG2->WMCR = 0U;

    /* The ROM may leave SysTick running; FreeRTOS starts it again. */
    SysTick->CTRL &= ~SysTick_CTRL_ENABLE_Msk;

    /* Instruction cache on (code runs from flash); the data cache comes on
     * with the MPU below. */
    if( ( SCB->CCR & SCB_CCR_IC_Msk ) == 0UL )
    {
        SCB_EnableICache();
    }

    /* The ROM may set this; return it to its reset value. */
    IOMUXC_GPR->GPR28 &= ~IOMUXC_GPR_GPR28_CACHE_USB_MASK;

    SCB->CCR |= SCB_CCR_DIV_0_TRP_Msk;   /* trap integer division by zero */
    __DSB();
    __ISB();

    vClockSetM7Run();
    vMpuCm7Init();
}
