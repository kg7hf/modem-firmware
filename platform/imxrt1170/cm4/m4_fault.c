/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The M4's faults, reported through the hand-off block for the M7 to print
 * (as on the DK1, platform/stm32mp15/cm4/startup): the faulting PC and CFSR,
 * then the core stops.
 */

#include <stdint.h>

#include "chip.h"
#include "m4_handoff.h"
#include "memory_map.h"

void prvFaultReport( const uint32_t * pulFrame ) __attribute__( ( used ) );
void prvFaultReport( const uint32_t * pulFrame )
{
    M4Handoff_t * const pxHandoff = ( M4Handoff_t * ) mmSHARED_M4;

    pxHandoff->m4_fault_pc = pulFrame[ 6 ];
    pxHandoff->m4_fault_cfsr = SCB->CFSR;
    pxHandoff->m4_state = m4hoSTATE_FAULT;
    __DSB();

    for( ; ; )
    {
    }
}

/* Hard, memory, bus and usage faults (the start-up's vector table). */
void Fault_Handler( void ) __attribute__( ( naked ) );
void Fault_Handler( void )
{
    __asm volatile (
        "   tst   lr, #4          \n"
        "   ite   eq              \n"
        "   mrseq r0, msp         \n"
        "   mrsne r0, psp         \n"
        "   b     prvFaultReport  \n"
        );
}
