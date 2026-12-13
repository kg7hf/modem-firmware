/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later AND MIT
 * Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
 * The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.
 */

/*
 * FreeRTOS kernel configuration for STM32MP157 Cortex-A7 core 0, derived
 * from the FreeRTOS CORTEX_A7_STM32MP157_DK_GCC community demo (MIT).
 */

#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

/*-----------------------------------------------------------
* Application specific definitions.
*
* These definitions should be adjusted for your particular hardware and
* application requirements.
*
* See https://www.FreeRTOS.org/a00110.html and
* https://www.FreeRTOS.org/Using-FreeRTOS-on-Cortex-A-Embedded-Processors.html
*----------------------------------------------------------*/

/* Cortex-A7 clock after SystemClock_Config() (PLL1).  The port does not use
 * this value; it is here for application code.  SystemCoreClock holds the
 * frequency actually set. */
#define configCPU_CLOCK_HZ                         800000000UL
#define configTICK_RATE_HZ                         ( ( TickType_t ) 1000 )

#define configUSE_PREEMPTION                       1
#define configUSE_TIME_SLICING                     1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION    1
#define configUSE_TICKLESS_IDLE                    0
#define configMAX_PRIORITIES                       ( 7 )
#define configMINIMAL_STACK_SIZE                   ( ( unsigned short ) 256 )
#define configMAX_TASK_NAME_LEN                    ( 12 )
#define configTICK_TYPE_WIDTH_IN_BITS              TICK_TYPE_WIDTH_32_BITS
#define configIDLE_SHOULD_YIELD                    1
#define configTASK_NOTIFICATION_ARRAY_ENTRIES      3
#define configQUEUE_REGISTRY_SIZE                  8
#define configENABLE_BACKWARD_COMPATIBILITY        0

/* Memory allocation.  The SYSRAM build has 256 KB in total. */
/* Both: every task is an os-frameworks service (static tasks, queues and
 * event groups), and the kernel provides the idle and timer tasks' static
 * memory.  Dynamic allocation stays on for the one object still created at
 * run time, the console mutex (console_lock.c, about 100 bytes). */
#define configSUPPORT_DYNAMIC_ALLOCATION           1
#define configSUPPORT_STATIC_ALLOCATION            1
#define configKERNEL_PROVIDED_STATIC_MEMORY        1
#define configUSE_EVENT_GROUPS                     1   /* os-frameworks stop receipts */
#define configTOTAL_HEAP_SIZE                      ( ( size_t ) ( 2 * 1024 ) )
#define configAPPLICATION_ALLOCATED_HEAP           0

/* Hooks. */
#define configUSE_IDLE_HOOK                        0
#define configUSE_TICK_HOOK                        0
#define configCHECK_FOR_STACK_OVERFLOW             2
#define configUSE_MALLOC_FAILED_HOOK               1
#define configUSE_DAEMON_TASK_STARTUP_HOOK         0

/* Run time and task stats. */
#define configGENERATE_RUN_TIME_STATS              1   /* the load report, see below */
#define configUSE_TRACE_FACILITY                   1
#define configUSE_STATS_FORMATTING_FUNCTIONS       0

/* Synchronisation primitives. */
#define configUSE_MUTEXES                          1
#define configUSE_RECURSIVE_MUTEXES                1
#define configUSE_COUNTING_SEMAPHORES              1
#define configUSE_QUEUE_SETS                       1
#define configUSE_TASK_NOTIFICATIONS               1

/* Co-routines are deprecated. */
#define configUSE_CO_ROUTINES                      0

/* Software timers. */
#define configUSE_TIMERS                           1
#define configTIMER_TASK_PRIORITY                  ( configMAX_PRIORITIES - 1 )
#define configTIMER_QUEUE_LENGTH                   8
#define configTIMER_TASK_STACK_DEPTH               ( configMINIMAL_STACK_SIZE * 2 )

/* API functions to include. */
#define INCLUDE_vTaskPrioritySet                   1
#define INCLUDE_uxTaskPriorityGet                  1
#define INCLUDE_vTaskDelete                        1
#define INCLUDE_vTaskSuspend                       1
#define INCLUDE_xTaskDelayUntil                    1
#define INCLUDE_vTaskDelay                         1
#define INCLUDE_xTaskGetSchedulerState             1
#define INCLUDE_xTaskGetCurrentTaskHandle          1
#define INCLUDE_uxTaskGetStackHighWaterMark        1
#define INCLUDE_xTaskGetIdleTaskHandle             1
#define INCLUDE_eTaskGetState                      1
#define INCLUDE_xTimerPendFunctionCall             1
#define INCLUDE_xTaskAbortDelay                    1
#define INCLUDE_xTaskGetHandle                     1
#define INCLUDE_xSemaphoreGetMutexHolder           1

/*-----------------------------------------------------------
* Cortex-A (GCC/ARM_CA9 port) settings.
*----------------------------------------------------------*/

/* Every task gets a floating point context, so any task can use VFP/NEON
 * without calling portTASK_USES_FLOATING_POINT().  The Cortex-A7 in the
 * STM32MP157 has VFPv4 with 32 double registers and NEON. */
#define configUSE_TASK_FPU_SUPPORT                 2

/* GIC-400 distributor, and the offset from it to the CPU interface. */
#define configINTERRUPT_CONTROLLER_BASE_ADDRESS            0xA0021000UL
#define configINTERRUPT_CONTROLLER_CPU_INTERFACE_OFFSET    0x1000UL

/* The GIC-400 implements 5 priority bits for secure accesses, so 32 levels.
 * The firmware runs in the secure world.  The port checks this at start-up. */
#define configUNIQUE_INTERRUPT_PRIORITIES                  32

/* Interrupts with a priority value at or above this (numerically) may call
 * FreeRTOS "FromISR" API functions.  Interrupts below it (numerically, so
 * logically higher priority) are never masked by the kernel but must not call
 * the API.  The port requires a value above configUNIQUE_INTERRUPT_PRIORITIES
 * / 2. */
#define configMAX_API_CALL_INTERRUPT_PRIORITY              18

/* The functions below are C: the kernel (C) calls them, and C++ files see
 * this header outside FreeRTOS.h's own extern "C" block. */
#ifdef __cplusplus
extern "C" {
#endif

/* Tick from the Cortex-A7 generic timer, see
 * platform/stm32mp15/ca7/src/freertos_tick.c. */
void vConfigureTickInterrupt( void );
void vClearTickInterrupt( void );
#define configSETUP_TICK_INTERRUPT()    vConfigureTickInterrupt()
#define configCLEAR_TICK_INTERRUPT()    vClearTickInterrupt()

/*-----------------------------------------------------------
* Assert and print.
*----------------------------------------------------------*/
void vAssertCalled( const char * pcFile,
                    unsigned long ulLine );
#define configASSERT( x )    if( ( x ) == 0 ) vAssertCalled( __FILE__, __LINE__ )

/* Run-time stats for the load report (common/src/image_main.cpp): each
 * task's time in microseconds from hal::time::now_us(), 64 bits so it never
 * wraps. */
#define configRUN_TIME_COUNTER_TYPE    unsigned long long
unsigned long long ullRunTimeCounterUs( void );
#define portCONFIGURE_TIMER_FOR_RUN_TIME_STATS()
#define portGET_RUN_TIME_COUNTER_VALUE()    ullRunTimeCounterUs()

/* Console printf (platform/stm32mp15/ca7/src/console.c). */
void vConsolePrintf( const char * pcFormat,
                     ... );
#define configPRINTF( X )    vConsolePrintf X

#ifdef __cplusplus
}
#endif

#endif /* FREERTOS_CONFIG_H */
