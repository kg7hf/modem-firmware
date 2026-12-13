/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later AND MIT
 * Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
 * The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.
 */

/*
 * GIC-400 set-up and interrupt dispatch for the FreeRTOS ARM_CA9 port.
 */

#ifndef GIC_H
#define GIC_H

#include <stdint.h>

typedef void ( * IRQHandler_t )( void * pvContext );

/* Number of interrupt IDs in the dispatch table (SGIs, PPIs and the
 * STM32MP157's SPIs). */
#define gicIRQ_COUNT    288UL

/* Set up the distributor and this core's CPU interface.  All interrupts are
 * Group 0 (secure world with FIQEn clear, so Group 0 is signalled as IRQ),
 * disabled, at the lowest priority, and shared interrupts are routed to
 * core 0. */
void vGICInit( void );

/* Handler called by vApplicationFPUSafeIRQHandler() for an interrupt ID. */
void vGICInstallHandler( uint32_t ulID,
                         IRQHandler_t pxHandler,
                         void * pvContext );

/* Priority in GIC priority-level units: 0 is the highest, the same numbering
 * as configMAX_API_CALL_INTERRUPT_PRIORITY.  An interrupt at the lowest level
 * (ulGICPriorityLevels() - 1) is never delivered, because the fully open
 * priority mask reads back as that same level; use
 * portLOWEST_USABLE_INTERRUPT_PRIORITY or higher. */
void vGICSetPriority( uint32_t ulID,
                      uint32_t ulPriority );

void vGICEnable( uint32_t ulID );
void vGICDisable( uint32_t ulID );

/* 32 for secure accesses on the STM32MP157. */
uint32_t ulGICPriorityLevels( void );
uint32_t ulGICNumberOfLines( void );

#endif /* GIC_H */
