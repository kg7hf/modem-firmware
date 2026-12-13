/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later AND MIT
 * Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
 * The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.
 */

/*
 * FreeRTOS tick from the Cortex-A7 generic timer.
 *
 * Each A7 core has its own generic timer, so each core can run its own
 * FreeRTOS instance without sharing a timer peripheral.  The counter is
 * driven by the STGEN, which this file starts if no earlier boot stage has.
 * In the secure world, CNTP_* is the secure physical timer (PPI 29); the
 * non-secure one (PPI 30) is routed too, in case an earlier stage switched
 * timers.  The compare value advances by a fixed amount each tick
 * (CNTP_CVAL, not CNTP_TVAL), so the tick does not drift with interrupt
 * latency.
 */

#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"

#include "stm32mp1xx.h"
#include "board.h"
#include "gic.h"

/* Defined in the ARM_CA9 port. */
extern void FreeRTOS_Tick_Handler( void );

/* STGENC_CNTCR bits (not defined by the CMSIS device header). */
#define tickSTGENC_CNTCR_EN      ( 1UL << 0 )
#define tickSTGENC_CNTCR_HDBG    ( 1UL << 1 ) /* Counter halts while the debugger has the core halted. */
#define tickSTGENSRC_HSI         ( 0x0UL )
#define tickCNTP_CTL_ENABLE      ( 1UL << 0 )

static uint64_t ullTickPeriod = 0;
static uint64_t ullNextCompare = 0;

/* Tick periods skipped because the core was held off (typically halted by a
 * debugger) for longer than one tick.  Debug aid. */
volatile uint32_t ulTicksSkipped = 0;

/*-----------------------------------------------------------*/

/* Start the STGEN and set CNTFRQ unless an earlier boot stage did.  Returns
 * the counter frequency. */
static uint32_t prvStartSystemCounter( void )
{
    uint32_t ulFrequency;

    RCC->MP_APB5ENSETR = RCC_MP_APB5ENSETR_STGENEN;
    __DSB();

    if( ( STGENC->CNTCR & tickSTGENC_CNTCR_EN ) == 0UL )
    {
        /* Counter stopped, so its clock source can be chosen safely. */
        RCC->STGENCKSELR = ( RCC->STGENCKSELR & ~RCC_STGENCKSELR_STGENSRC ) | tickSTGENSRC_HSI;
        ulFrequency = ulBoardHSIFrequency();
        STGENC->CNTFID0 = ulFrequency;
        STGENC->CNTCVL = 0UL;
        STGENC->CNTCVU = 0UL;
        STGENC->CNTCR = tickSTGENC_CNTCR_EN | tickSTGENC_CNTCR_HDBG;
    }
    else
    {
        ulFrequency = STGENC->CNTFID0;
    }

    /* CNTFRQ is writable only from the secure world at PL1. */
    if( __get_CNTFRQ() != ulFrequency )
    {
        __set_CNTFRQ( ulFrequency );
        __ISB();
    }

    return ulFrequency;
}
/*-----------------------------------------------------------*/

static void prvTickInterruptHandler( void * pvContext )
{
    ( void ) pvContext;

    /* Increments the tick and calls configCLEAR_TICK_INTERRUPT() =
     * vClearTickInterrupt() before returning. */
    FreeRTOS_Tick_Handler();
}
/*-----------------------------------------------------------*/

/* configSETUP_TICK_INTERRUPT(): called by the port from xPortStartScheduler()
 * with interrupts disabled in the CPU. */
void vConfigureTickInterrupt( void )
{
    uint32_t ulFrequency = prvStartSystemCounter();

    ullTickPeriod = ( uint64_t ) ( ulFrequency / configTICK_RATE_HZ );
    configASSERT( ullTickPeriod > 0ULL );

    __set_CNTP_CTL( 0UL );
    __ISB();
    ullNextCompare = __get_CNTPCT() + ullTickPeriod;
    __set_CNTP_CVAL( ullNextCompare );
    __ISB();

    /* The tick must run at the lowest priority that can actually be taken:
     * portLOWEST_USABLE_INTERRUPT_PRIORITY.  With all interrupts unmasked the
     * priority mask reads back as the lowest implemented level, and the GIC
     * only signals interrupts strictly higher than the mask, so an interrupt
     * at the lowest level is never delivered. */
    vGICInstallHandler( SecurePhysicalTimer_IRQn, prvTickInterruptHandler, NULL );
    vGICInstallHandler( NonSecurePhysicalTimer_IRQn, prvTickInterruptHandler, NULL );
    vGICSetPriority( SecurePhysicalTimer_IRQn, portLOWEST_USABLE_INTERRUPT_PRIORITY );
    vGICSetPriority( NonSecurePhysicalTimer_IRQn, portLOWEST_USABLE_INTERRUPT_PRIORITY );
    vGICEnable( SecurePhysicalTimer_IRQn );
    vGICEnable( NonSecurePhysicalTimer_IRQn );

    __set_CNTP_CTL( tickCNTP_CTL_ENABLE );
    __ISB();
}
/*-----------------------------------------------------------*/

/* configCLEAR_TICK_INTERRUPT(): moves the compare value on one period, which
 * also clears the timer's interrupt condition. */
void vClearTickInterrupt( void )
{
    uint64_t ullNow;

    __ISB();
    ullNow = __get_CNTPCT();
    ullNextCompare += ullTickPeriod;

    if( ullNextCompare <= ullNow )
    {
        /* More than a period behind: resynchronise instead of delivering a
         * burst of catch-up ticks. */
        ulTicksSkipped += ( uint32_t ) ( ( ullNow - ullNextCompare ) / ullTickPeriod ) + 1UL;
        ullNextCompare = ullNow + ullTickPeriod;
    }

    __set_CNTP_CVAL( ullNextCompare );
    __ISB();
}
/*-----------------------------------------------------------*/
