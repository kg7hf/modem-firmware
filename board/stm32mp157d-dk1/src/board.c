/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later AND MIT
 * Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
 * The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.
 */

/*
 * Board initialisation, status print-out and fault reporting.
 */

#include <stdint.h>

#include "stm32mp1xx.h"
#include "board.h"
#include "gic.h"
#include "console.h"
#include "led.h"
#include "clock.h"

/*-----------------------------------------------------------*/

uint32_t ulBoardHSIFrequency( void )
{
    return boardHSI_FREQUENCY_HZ >> ( RCC->HSICFGR & RCC_HSICFGR_HSIDIV );
}
/*-----------------------------------------------------------*/

void vBoardInit( void )
{
    vConsoleInit( boardCONSOLE_BAUD_RATE );
    vLEDInit();
    vGICInit();
}
/*-----------------------------------------------------------*/

/* "800.00" style: MHz with two decimals. */
static void prvPrintMHz( const char * pcName,
                         uint32_t ulHz )
{
    vConsolePrintf( "  %-5s %4u.%02u", pcName, ( unsigned ) ( ulHz / 1000000UL ), ( unsigned ) ( ( ulHz % 1000000UL ) / 10000UL ) );
}
/*-----------------------------------------------------------*/

void vBoardPrintClocks( void )
{
    static const char * const pcErrors[] = { "", "HSE did not start", "a PLL did not lock", "a clock switch timed out" };
    static const char cOutputs[] = { 'P', 'Q', 'R' };
    const ClockStatus_t * pxStatus = pxClockGetStatus();
    uint32_t ulError = ( uint32_t ) ( -pxStatus->lResult );
    uint32_t ulPLL;
    uint32_t ulOutput;

    if( pxStatus->lResult != 0 )
    {
        vConsolePrintf( "  CLOCK   set-up failed (%s), still on the HSI\r\n", ( ulError < 4UL ) ? pcErrors[ ulError ] : "?" );
    }

    vConsolePrintf( "  Part    RPN 0x%02x (%s)   PMIC 0x%02x   VDDCORE %u mV\r\n",
                    ( unsigned ) pxStatus->ulPartNumber,
                    ( ( pxStatus->ulPartNumber & 0x80UL ) != 0UL ) ? "800 MHz rated" : "650 MHz rated",
                    ( unsigned ) pxStatus->ucPMICVersion,
                    ( unsigned ) pxStatus->ulVDDCOREmV );

    vConsolePrintf( "  Clocks in MHz:\r\n" );
    prvPrintMHz( "MPU", ulClockGetMPUHz() );
    vConsolePrintf( "  (measured %u)\r\n", ( unsigned ) ( ( ulClockMeasureCPUHz( 10000UL ) + 500000UL ) / 1000000UL ) );
    prvPrintMHz( "AXI", ulClockGetAXIHz() );
    prvPrintMHz( "APB4", ulClockGetAPBHz( 4UL ) );
    prvPrintMHz( "APB5", ulClockGetAPBHz( 5UL ) );
    vConsolePrintf( "\r\n" );
    prvPrintMHz( "MCU", ulClockGetMCUHz() );
    prvPrintMHz( "APB1", ulClockGetAPBHz( 1UL ) );
    prvPrintMHz( "APB2", ulClockGetAPBHz( 2UL ) );
    prvPrintMHz( "APB3", ulClockGetAPBHz( 3UL ) );
    vConsolePrintf( "\r\n" );

    for( ulPLL = 1UL; ulPLL <= 4UL; ulPLL++ )
    {
        vConsolePrintf( "  PLL%u ", ( unsigned ) ulPLL );

        for( ulOutput = 0UL; ulOutput < 3UL; ulOutput++ )
        {
            char pcName[ 2 ] = { cOutputs[ ulOutput ], '\0' };
            prvPrintMHz( pcName, ulClockGetPLLHz( ulPLL, cOutputs[ ulOutput ] ) );
        }

        vConsolePrintf( "\r\n" );
    }

    vConsolePrintf( "  CNTFRQ  %u Hz (STGEN on %s)   UART4, I2C4 on HSI %u Hz\r\n",
                    ( unsigned ) __get_CNTFRQ(),
                    ( ( RCC->STGENCKSELR & RCC_STGENCKSELR_STGENSRC ) == 1UL ) ? "HSE" : "HSI",
                    ( unsigned ) ulBoardHSIFrequency() );
}
/*-----------------------------------------------------------*/

void vBoardPrintInfo( const char * pcTitle )
{
    extern uint32_t __image_start__;
    extern uint32_t __image_end__;
    uint32_t ulMPIDR = __get_MPIDR();

    vConsolePrintf( "\r\n\r\n%s\r\n", pcTitle );
    vConsolePrintf( "  MIDR    0x%08x   MPIDR 0x%08x (core %u)\r\n", ( unsigned ) boardGET_MIDR(), ( unsigned ) ulMPIDR, ( unsigned ) ( ulMPIDR & 0xFFUL ) );
    vConsolePrintf( "  SCTLR   0x%08x   ACTLR 0x%08x\r\n", ( unsigned ) __get_SCTLR(), ( unsigned ) __get_ACTLR() );
    vConsolePrintf( "  World   %s\r\n", ( ( boardGET_SCR() & 1UL ) == 0UL ) ? "secure" : "non-secure" );
    vBoardPrintClocks();
    /* Only once the GIC is set up (stage 1 runs without interrupts). */
    if( ulGICNumberOfLines() != 0UL )
    {
        vConsolePrintf( "  GIC     %u priority levels, %u interrupt lines\r\n", ( unsigned ) ulGICPriorityLevels(), ( unsigned ) ulGICNumberOfLines() );
    }

    vConsolePrintf( "  Image   0x%08x - 0x%08x\r\n", ( unsigned ) &__image_start__, ( unsigned ) &__image_end__ );
}
/*-----------------------------------------------------------*/

void vBoardFaultHandler( uint32_t ulType,
                         uint32_t ulReturnAddress,
                         uint32_t ulSPSR )
{
    static const char * const pcNames[] = { "Undefined instruction", "Prefetch abort", "Data abort", "FIQ" };
    const char * pcName = ( ulType < 4UL ) ? pcNames[ ulType ] : "Unknown";

    vConsolePrintf( "\r\n*** %s ***\r\n", pcName );
    vConsolePrintf( "  LR (exception return) 0x%08x  SPSR 0x%08x\r\n", ( unsigned ) ulReturnAddress, ( unsigned ) ulSPSR );

    if( ulType == 1UL )
    {
        vConsolePrintf( "  IFSR 0x%08x  IFAR 0x%08x\r\n", ( unsigned ) __get_IFSR(), ( unsigned ) boardGET_IFAR() );
    }
    else if( ulType == 2UL )
    {
        vConsolePrintf( "  DFSR 0x%08x  DFAR 0x%08x  (faulting instruction near LR-8)\r\n", ( unsigned ) __get_DFSR(), ( unsigned ) boardGET_DFAR() );
    }

    vConsolePrintf( "Stopped.  Attach a debugger to inspect.\r\n" );

    for( ; ; )
    {
        /* Stay here so a debugger can look at the state. */
    }
}
/*-----------------------------------------------------------*/
