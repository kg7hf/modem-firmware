/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * FreeRTOS on the SK-AM64's M4F (ARM_CM4F port): the control role.  As the
 * EVK's M4 (board/mimxrt1170-evk/images/cm4), with the M4F's memory: .bss
 * in its 64 KiB DRAM, the heap in MSRAM (am64x_m4f.ld, .bss.msram.*).
 *
 * Interrupt priorities are written for 3 implemented NVIC bits (TI's M4F
 * configuration masks at 0xE0); they are valid with more.
 */

#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
extern uint32_t SystemCoreClock;
void vAssertCalled( const char * pcFile,
                    unsigned long ulLine );
#ifdef __cplusplus
}
#endif

#define configCPU_CLOCK_HZ                         ( SystemCoreClock )   /* 400 MHz, from the hand-off block */
#define configTICK_RATE_HZ                         ( ( TickType_t ) 1000 )
#define configTICK_TYPE_WIDTH_IN_BITS              TICK_TYPE_WIDTH_32_BITS
#define configUSE_PREEMPTION                       1
#define configUSE_TIME_SLICING                     1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION    1
#define configMAX_PRIORITIES                       8
#define configMINIMAL_STACK_SIZE                   ( ( uint16_t ) 256 )
#define configMAX_TASK_NAME_LEN                    16
#define configIDLE_SHOULD_YIELD                    1
#define configSUPPORT_DYNAMIC_ALLOCATION           1
#define configSUPPORT_STATIC_ALLOCATION            1
#define configKERNEL_PROVIDED_STATIC_MEMORY        1
#define configUSE_EVENT_GROUPS                     1   /* os-frameworks stop receipts */
#define configTOTAL_HEAP_SIZE                      ( ( size_t ) ( 32 * 1024 ) )
#define configAPPLICATION_ALLOCATED_HEAP           1   /* ucHeap in MSRAM (image heap, hal_m4f.cpp) */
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

#define configKERNEL_INTERRUPT_PRIORITY            ( 7 << 5 )   /* 0xE0, the lowest with 3 bits */
#define configMAX_SYSCALL_INTERRUPT_PRIORITY       ( 5 << 5 )   /* 0xA0 */

#define INCLUDE_vTaskDelay                         1
#define INCLUDE_xTaskDelayUntil                    1
#define INCLUDE_vTaskSuspend                       1
#define INCLUDE_vTaskDelete                        1
#define INCLUDE_xTaskGetSchedulerState             1
#define INCLUDE_xTaskGetCurrentTaskHandle          1
#define INCLUDE_uxTaskGetStackHighWaterMark        1

#define configASSERT( x )    if( ( x ) == 0 ) vAssertCalled( __FILE__, __LINE__ )

#endif /* FREERTOS_CONFIG_H */
