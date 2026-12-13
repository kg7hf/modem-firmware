/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later AND MIT
 * Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
 * The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.
 */

/*
 * GIC-400 set-up and the FreeRTOS IRQ dispatch hook.
 *
 * The FreeRTOS ARM_CA9 port owns the IRQ vector.  It acknowledges the
 * interrupt, manages nesting and the priority mask, and writes the end of
 * interrupt register.  In between it calls vApplicationFPUSafeIRQHandler()
 * (below) with the acknowledge register value, after saving the FPU
 * registers, so handlers may use floating point.
 */

#include <stddef.h>
#include <stdint.h>

#include "stm32mp1xx.h"
#include "gic.h"

#define gicINTERRUPT_ID_MASK    ( 0x3FFUL )
#define gicFIRST_SPI            ( 32UL )
#define gicCPU0_TARGET          ( 0x01UL )
#define gicFIRST_SPECIAL_ID     ( 1020UL )

typedef struct
{
    IRQHandler_t pxHandler;
    void * pvContext;
} IRQEntry_t;

static IRQEntry_t xIRQTable[ gicIRQ_COUNT ];
static uint32_t ulPriorityShift = 0;
static uint32_t ulNumberOfLines = 0;

/* Interrupts that arrived with no handler installed.  Debug aid. */
volatile uint32_t ulUnhandledIRQCount = 0;
volatile uint32_t ulLastUnhandledIRQ = 0;

/*-----------------------------------------------------------*/

void vGICInit( void )
{
    uint32_t ulID;
    uint32_t ulImplemented;

    GICDistributor->CTLR = 0UL;

    ulNumberOfLines = 32UL * ( ( GICDistributor->TYPER & 0x1FUL ) + 1UL );

    if( ulNumberOfLines > gicIRQ_COUNT )
    {
        ulNumberOfLines = gicIRQ_COUNT;
    }

    /* How many priority bits are implemented: write all ones and see which
     * bits stick. */
    GIC_SetPriority( ( IRQn_Type ) gicFIRST_SPI, 0xFFUL );
    ulImplemented = GIC_GetPriority( ( IRQn_Type ) gicFIRST_SPI );
    ulPriorityShift = 0;

    while( ( ulPriorityShift < 8UL ) && ( ( ulImplemented & ( 1UL << ulPriorityShift ) ) == 0UL ) )
    {
        ulPriorityShift++;
    }

    /* Disable, clear, Group 0, lowest priority; SPIs to core 0.
     *
     * Active state is cleared as well.  A debugger can load this image over
     * one that was halted (or had faulted) inside an interrupt handler.  The
     * GIC then still holds that interrupt as active, and the CPU interface's
     * running priority stays at its level, which silently blocks every
     * interrupt at that priority or lower - the tick included. */
    for( ulID = 0; ulID < ulNumberOfLines; ulID += 32UL )
    {
        GICDistributor->ICENABLER[ ulID / 32UL ] = 0xFFFFFFFFUL;
        GICDistributor->ICPENDR[ ulID / 32UL ] = 0xFFFFFFFFUL;
        GICDistributor->ICACTIVER[ ulID / 32UL ] = 0xFFFFFFFFUL;
        GICDistributor->IGROUPR[ ulID / 32UL ] = 0UL;
    }

    /* Forget any active priorities the CPU interface recorded for the
     * previous image.  Writing 0 is the architected way to clear them. */
    for( ulID = 0; ulID < 4UL; ulID++ )
    {
        GICInterface->APR[ ulID ] = 0UL;
    }

    for( ulID = 0; ulID < ulNumberOfLines; ulID += 4UL )
    {
        GICDistributor->IPRIORITYR[ ulID / 4UL ] = 0xFFFFFFFFUL;

        if( ulID >= gicFIRST_SPI )
        {
            GICDistributor->ITARGETSR[ ulID / 4UL ] = gicCPU0_TARGET * 0x01010101UL;
        }
    }

    /* Group 0 forwarding on. */
    GICDistributor->CTLR = 1UL;

    /* CPU interface: no masking yet (FreeRTOS takes over the priority mask
     * when the scheduler starts), binary point 0 as the port requires, Group
     * 0 enabled and signalled as IRQ. */
    GICInterface->PMR = 0xFFUL;
    GICInterface->BPR = 0UL;
    GICInterface->CTLR = 1UL;
}
/*-----------------------------------------------------------*/

void vGICInstallHandler( uint32_t ulID,
                         IRQHandler_t pxHandler,
                         void * pvContext )
{
    if( ulID < gicIRQ_COUNT )
    {
        xIRQTable[ ulID ].pvContext = pvContext;
        xIRQTable[ ulID ].pxHandler = pxHandler;
    }
}
/*-----------------------------------------------------------*/

void vGICSetPriority( uint32_t ulID,
                      uint32_t ulPriority )
{
    if( ulID < ulNumberOfLines )
    {
        GIC_SetPriority( ( IRQn_Type ) ulID, ( ulPriority << ulPriorityShift ) & 0xFFUL );
    }
}
/*-----------------------------------------------------------*/

void vGICEnable( uint32_t ulID )
{
    if( ulID < ulNumberOfLines )
    {
        GIC_EnableIRQ( ( IRQn_Type ) ulID );
    }
}
/*-----------------------------------------------------------*/

void vGICDisable( uint32_t ulID )
{
    if( ulID < ulNumberOfLines )
    {
        GIC_DisableIRQ( ( IRQn_Type ) ulID );
    }
}
/*-----------------------------------------------------------*/

uint32_t ulGICPriorityLevels( void )
{
    return 1UL << ( 8UL - ulPriorityShift );
}
/*-----------------------------------------------------------*/

uint32_t ulGICNumberOfLines( void )
{
    return ulNumberOfLines;
}
/*-----------------------------------------------------------*/

/* Called by the FreeRTOS ARM_CA9 port's IRQ handler with the FPU context
 * already saved. */
void vApplicationFPUSafeIRQHandler( uint32_t ulICCIAR )
{
    uint32_t ulID = ulICCIAR & gicINTERRUPT_ID_MASK;

    if( ( ulID < gicIRQ_COUNT ) && ( xIRQTable[ ulID ].pxHandler != NULL ) )
    {
        xIRQTable[ ulID ].pxHandler( xIRQTable[ ulID ].pvContext );
    }
    else if( ulID < gicFIRST_SPECIAL_ID )
    {
        ulUnhandledIRQCount++;
        ulLastUnhandledIRQ = ulID;
    }
}
/*-----------------------------------------------------------*/
