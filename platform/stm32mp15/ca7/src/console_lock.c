/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The console lock for an image that runs FreeRTOS (see console.h): a
 * recursive mutex, so that records from several tasks do not interleave.
 *
 * It is taken only where blocking is allowed: a task (System mode), the
 * scheduler running, outside interrupts and critical sections.  Anywhere else
 * (fault and abort handlers, interrupts, before the scheduler starts) the
 * console writes straight through, as it always did, so a fault report is
 * never held up.  A lock not obtained within consoleLOCK_WAIT_MS also writes
 * straight through: better a mixed line than a lost one.
 */

#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

#include "console.h"
#include "console_lock.h"

#define consoleLOCK_WAIT_MS    1000U
#define consoleMODE_MASK       0x1FUL
#define consoleMODE_SYSTEM     0x1FUL

/* The ARM_CA9 port's own counters (port.c). */
extern volatile uint32_t ulCriticalNesting;
extern volatile uint32_t ulPortInterruptNesting;

static SemaphoreHandle_t xConsoleMutex;

void vConsoleLockInit( void )
{
    xConsoleMutex = xSemaphoreCreateRecursiveMutex();
    configASSERT( xConsoleMutex != NULL );
}

static int prvMayBlock( void )
{
    uint32_t ulCpsr;

    __asm volatile ( "mrs %0, cpsr" : "=r" ( ulCpsr ) );

    return ( xConsoleMutex != NULL ) &&
           ( ( ulCpsr & consoleMODE_MASK ) == consoleMODE_SYSTEM ) &&
           ( ulPortInterruptNesting == 0UL ) &&
           ( ulCriticalNesting == 0UL ) &&
           ( xTaskGetSchedulerState() == taskSCHEDULER_RUNNING );
}

uint32_t ulConsoleLockHook( void )
{
    if( !prvMayBlock() )
    {
        return 0UL;
    }

    return ( xSemaphoreTakeRecursive( xConsoleMutex, pdMS_TO_TICKS( consoleLOCK_WAIT_MS ) ) == pdPASS ) ? 1UL : 0UL;
}

void vConsoleUnlockHook( uint32_t ulTaken )
{
    if( ulTaken != 0UL )
    {
        ( void ) xSemaphoreGiveRecursive( xConsoleMutex );
    }
}
