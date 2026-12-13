/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * FreeRTOS configuration: the R5FSS0-0 image on the SK-AM64 (the boot core,
 * the modem role).  Kernel port: portable/GCC/ARM_CRx_No_GIC, with TI's VIM
 * (platform/am64x/r5f/vim.cpp) and DMTimer8 as the tick (tick.cpp).
 */
#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
void vAssertCalled( const char * pcFile,
                    unsigned long ulLine );
void vConfigureTickInterrupt( void );
void vClearTickInterrupt( void );
extern volatile uint32_t r5f_eoi_sink;
#ifdef __cplusplus
}
#endif

#define configCPU_CLOCK_HZ                         ( 800000000UL )
#define configTICK_RATE_HZ                         ( ( TickType_t ) 1000 )
#define configTICK_TYPE_WIDTH_IN_BITS              TICK_TYPE_WIDTH_32_BITS
#define configUSE_PREEMPTION                       1
#define configUSE_TIME_SLICING                     1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION    1
#define configMAX_PRIORITIES                       8
#define configMINIMAL_STACK_SIZE                   ( ( uint16_t ) 512 )
#define configMAX_TASK_NAME_LEN                    16
#define configIDLE_SHOULD_YIELD                    1
#define configSUPPORT_DYNAMIC_ALLOCATION           1
#define configSUPPORT_STATIC_ALLOCATION            1
#define configKERNEL_PROVIDED_STATIC_MEMORY        1
#define configUSE_EVENT_GROUPS                     1   /* os-frameworks stop receipts */
#define configTOTAL_HEAP_SIZE                      ( ( size_t ) ( 1024 * 1024 ) )   /* in DDR */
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

/* ARM_CRx_No_GIC: the VIM's 16 priorities; every task has an FPU context
 * (the modem's DSP); the R5F's VFPv3 has 16 double registers. */
#define configUNIQUE_INTERRUPT_PRIORITIES          16
#define configUSE_TASK_FPU_SUPPORT                 2
#define configFPU_D32                              0
#define configSETUP_TICK_INTERRUPT()               vConfigureTickInterrupt()
#define configCLEAR_TICK_INTERRUPT()               vClearTickInterrupt()
/* The port writes here after each interrupt; the VIM is acknowledged in
 * vim.cpp, where the interrupt's number is known. */
#define configEOI_ADDRESS                          ( ( uint32_t ) &r5f_eoi_sink )

#define INCLUDE_vTaskDelay                         1
#define INCLUDE_xTaskDelayUntil                    1
#define INCLUDE_vTaskSuspend                       1
#define INCLUDE_vTaskDelete                        1
#define INCLUDE_xTaskGetSchedulerState             1
#define INCLUDE_xTaskGetCurrentTaskHandle          1
#define INCLUDE_uxTaskGetStackHighWaterMark        1

#define configASSERT( x )    if( ( x ) == 0 ) vAssertCalled( __FILE__, __LINE__ )

#endif /* FREERTOS_CONFIG_H */
