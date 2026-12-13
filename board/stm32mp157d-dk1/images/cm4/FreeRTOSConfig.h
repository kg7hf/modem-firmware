/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * FreeRTOS configuration for the Cortex-M4 (GCC/ARM_CM4F port).
 *
 * The M4 runs from PLL3 P (about 208.9 MHz), set up by the A7; the actual
 * frequency comes from the boot hand-off block into SystemCoreClock.
 */

#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

#include <stdint.h>

/* The declarations below are C: the kernel (C) uses them, and C++ files see
 * this header outside FreeRTOS.h's own extern "C" block. */
#ifdef __cplusplus
extern "C" {
#endif

extern uint32_t SystemCoreClock;

void vAssertCalled( const char * pcFile,
                    unsigned long ulLine );

/* Run-time stats for the load report (common/src/image_main.cpp): each
 * task's time in microseconds from hal::time::now_us(), 64 bits so it never
 * wraps. */
#define configGENERATE_RUN_TIME_STATS     1
#define configRUN_TIME_COUNTER_TYPE       uint64_t
uint64_t ullRunTimeCounterUs( void );
#define portCONFIGURE_TIMER_FOR_RUN_TIME_STATS()
#define portGET_RUN_TIME_COUNTER_VALUE()  ullRunTimeCounterUs()
#define INCLUDE_xTaskGetIdleTaskHandle    1

#ifdef __cplusplus
}
#endif

#define configCPU_CLOCK_HZ                         ( SystemCoreClock )
#define configTICK_RATE_HZ                         ( ( TickType_t ) 1000 )
#define configTICK_TYPE_WIDTH_IN_BITS              TICK_TYPE_WIDTH_32_BITS

#define configUSE_PREEMPTION                       1
#define configUSE_TIME_SLICING                     1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION    1
#define configMAX_PRIORITIES                       8
#define configMINIMAL_STACK_SIZE                   ( ( uint16_t ) 256 )
#define configMAX_TASK_NAME_LEN                    16
#define configIDLE_SHOULD_YIELD                    1

/* Both: os-frameworks' tasks, queues and event groups are static; code that
 * has not moved onto it still allocates from the heap.  The kernel provides
 * the idle and timer tasks' static memory. */
#define configSUPPORT_DYNAMIC_ALLOCATION           1
#define configSUPPORT_STATIC_ALLOCATION            1
#define configKERNEL_PROVIDED_STATIC_MEMORY        1
#define configUSE_EVENT_GROUPS                     1   /* os-frameworks stop receipts */
/* Measured on the DK1 (the memory report, common/src/image_main.cpp): 184
 * bytes ever used, with the station scanning and the PC link reconnecting.
 * 4 KB leaves room; 64 KB held half of SRAM1. */
#define configTOTAL_HEAP_SIZE                      ( ( size_t ) ( 4 * 1024 ) )

#define configUSE_MUTEXES                          1
#define configUSE_RECURSIVE_MUTEXES                1
#define configUSE_COUNTING_SEMAPHORES              1
#define configUSE_TASK_NOTIFICATIONS               1
#define configQUEUE_REGISTRY_SIZE                  8

#define configUSE_TIMERS                           1
#define configTIMER_TASK_PRIORITY                  ( configMAX_PRIORITIES - 1 )
#define configTIMER_QUEUE_LENGTH                   8
#define configTIMER_TASK_STACK_DEPTH               ( configMINIMAL_STACK_SIZE * 2 )

#define configUSE_IDLE_HOOK                        0
#define configUSE_TICK_HOOK                        0
#define configUSE_MALLOC_FAILED_HOOK               1
#define configCHECK_FOR_STACK_OVERFLOW             2

/* uxTaskGetSystemState() for the memory report (common/src/image_main.cpp). */
#define configUSE_TRACE_FACILITY                   1

/* Cortex-M4 interrupt priorities: 4 implemented bits (__NVIC_PRIO_BITS).
 * Interrupts that call FromISR functions (OTG for TinyUSB) need a priority
 * value of configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY or more. */
#define configPRIO_BITS                            4
#define configLIBRARY_LOWEST_INTERRUPT_PRIORITY    15
#define configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY 5
#define configKERNEL_INTERRUPT_PRIORITY            ( configLIBRARY_LOWEST_INTERRUPT_PRIORITY << ( 8 - configPRIO_BITS ) )
#define configMAX_SYSCALL_INTERRUPT_PRIORITY       ( configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY << ( 8 - configPRIO_BITS ) )

#define INCLUDE_vTaskDelay                         1
#define INCLUDE_xTaskDelayUntil                    1
#define INCLUDE_vTaskSuspend                       1
#define INCLUDE_vTaskDelete                        1
#define INCLUDE_xTaskGetSchedulerState             1
#define INCLUDE_xTaskGetCurrentTaskHandle          1
#define INCLUDE_uxTaskGetStackHighWaterMark        1

#define configASSERT( x )    if( ( x ) == 0 ) vAssertCalled( __FILE__, __LINE__ )

#endif /* FREERTOS_CONFIG_H */
