/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later AND MIT
 * Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
 * The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.
 */

/*
 * STM32MP157 DK1/DK2 board support for Cortex-A7 core 0.
 */

#ifndef BOARD_H
#define BOARD_H

#include <stdint.h>

#include "stm32mp1xx.h"

/*-----------------------------------------------------------
* Board configuration.
*----------------------------------------------------------*/

/* Console on UART4, the ST-LINK virtual COM port. */
#define boardCONSOLE_BAUD_RATE    115200UL

/* HSI oscillator nominal frequency, before HSIDIV. */
#define boardHSI_FREQUENCY_HZ     64000000UL

/* Define boardDDR_IS_INITIALISED (CMake option BOARD_DDR_INITIALISED) only
 * when an earlier boot stage has set up DDR.  The SYSRAM build leaves it
 * undefined, and DDR stays unmapped. */

/*-----------------------------------------------------------
* CP15 registers that CMSIS-Core(A) has no accessor for.
*----------------------------------------------------------*/
#define boardCP15_READ( op1, crn, crm, op2 )                                                       \
    ( { uint32_t ulValue;                                                                          \
        __asm volatile ( "MRC p15, " #op1 ", %0, " #crn ", " #crm ", " #op2 : "=r" ( ulValue ) ); \
        ulValue; } )

#define boardCP15_WRITE( op1, crn, crm, op2, value ) \
    __asm volatile ( "MCR p15, " #op1 ", %0, " #crn ", " #crm ", " #op2 ::"r" ( ( uint32_t ) ( value ) ) : "memory" )

#define boardGET_MIDR()            boardCP15_READ( 0, c0, c0, 0 )
#define boardGET_SCR()             boardCP15_READ( 0, c1, c1, 0 )
#define boardGET_DFAR()            boardCP15_READ( 0, c6, c0, 0 )
#define boardGET_IFAR()            boardCP15_READ( 0, c6, c0, 2 )
#define boardSET_TTBCR( value )    boardCP15_WRITE( 0, c2, c0, 2, value )

/*-----------------------------------------------------------
* Board API.
*----------------------------------------------------------*/

/* Console, LED and interrupt controller.  Called from main(). */
void vBoardInit( void );

/* Print pcTitle, then the CPU and board state, to the console. */
void vBoardPrintInfo( const char * pcTitle );

/* Print the clock tree, part number and VDDCORE (part of
 * vBoardPrintInfo()). */
void vBoardPrintClocks( void );

/* Frequency of the hsi_ker_ck kernel clock (HSI after HSIDIV). */
uint32_t ulBoardHSIFrequency( void );

/* Set up the translation table and turn the MMU and caches on.  Called from
 * SystemInit(). */
void vMMUInit( void );

/* Map the DDR at 0xC0000000 (identity, ulSizeMB 1 MB sections), once the DDR
 * controller is up: never before, since speculative accesses to an
 * uninitialised controller can lock up the bus.  xCached 0: Normal
 * non-cacheable and never executable (stage 1: nothing to clean before the
 * next stage runs); 1: Normal write-back cached. */
void vMMUMapDDR( uint32_t ulSizeMB,
                 int xCached );

/* Called from the fault vectors in the start-up code.  Never returns. */
void vBoardFaultHandler( uint32_t ulType,
                         uint32_t ulReturnAddress,
                         uint32_t ulSPSR ) __attribute__( ( noreturn ) );

/* Write back and invalidate the whole data cache hierarchy (start-up code,
 * uses no stack). */
void vCacheCleanInvalidateAll( void );

#endif /* BOARD_H */
