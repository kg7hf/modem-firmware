/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Cortex-M4 vector table and reset handler.
 *
 * The M4 starts with VTOR = 0, so it reads its initial stack pointer and
 * reset vector from RETRAM offset 0, where the linker places .isr_vector.
 * SVC, PendSV and SysTick go straight to the FreeRTOS ARM_CM4F port.  Every
 * peripheral interrupt goes to Default_Handler except the ones an
 * application installs here (OTG for TinyUSB).
 */

#include <stdint.h>

#include "stm32mp1xx.h"
#include "memory_map.h"
#include "m4_handoff.h"

#define startupIRQ_COUNT    150U    /* WAKEUP_PIN_IRQn (149) is the last */

extern uint32_t _estack;
extern uint32_t _sidata;
extern uint32_t _sdata;
extern uint32_t _edata;
extern uint32_t _sbss;
extern uint32_t _ebss;
extern uint32_t _susb_dma;
extern uint32_t _eusb_dma;

/* C++ static constructors (linker script .init_array). */
typedef void ( * InitFunction_t )( void );
extern InitFunction_t __init_array_start[];
extern InitFunction_t __init_array_end[];

extern int main( void );
extern void SystemInit( void );

/* FreeRTOS ARM_CM4F port. */
extern void vPortSVCHandler( void );
extern void xPortPendSVHandler( void );
extern void xPortSysTickHandler( void );

/* Peripheral handlers used by the firmware. */
extern void OTG_IRQHandler( void );
extern void USBH_EHCI_IRQHandler( void );

void Reset_Handler( void );
void Default_Handler( void );
void HardFault_Handler( void ) __attribute__( ( naked ) );

/*-----------------------------------------------------------*/

void Reset_Handler( void )
{
    uint32_t * pulSource = &_sidata;
    uint32_t * pulDest = &_sdata;

    while( pulDest < &_edata )
    {
        *pulDest++ = *pulSource++;
    }

    for( pulDest = &_sbss; pulDest < &_ebss; pulDest++ )
    {
        *pulDest = 0UL;
    }

    /* USB host DMA area in SYSRAM: zero-initialised like .bss. */
    for( pulDest = &_susb_dma; pulDest < &_eusb_dma; pulDest++ )
    {
        *pulDest = 0UL;
    }

    SystemInit();

    for( InitFunction_t * pxInit = __init_array_start; pxInit < __init_array_end; pxInit++ )
    {
        ( *pxInit )();
    }

    ( void ) main();

    for( ; ; )
    {
    }
}
/*-----------------------------------------------------------*/

/* Record where the fault happened for the A7 to report, then stop. */
void prvFaultReport( const uint32_t * pulFrame,
                     uint32_t ulExcReturn ) __attribute__( ( used ) );
void prvFaultReport( const uint32_t * pulFrame,
                     uint32_t ulExcReturn )
{
    M4Handoff_t * pxHandoff = ( M4Handoff_t * ) mmSHARED_M4;

    ( void ) ulExcReturn;
    pxHandoff->m4_fault_pc = pulFrame[ 6 ];
    pxHandoff->m4_fault_cfsr = SCB->CFSR;
    pxHandoff->m4_state = m4hoSTATE_FAULT;
    __DSB();

    for( ; ; )
    {
    }
}

void HardFault_Handler( void )
{
    __asm volatile (
        "   tst   lr, #4          \n"
        "   ite   eq              \n"
        "   mrseq r0, msp         \n"
        "   mrsne r0, psp         \n"
        "   mov   r1, lr          \n"
        "   b     prvFaultReport  \n"
        );
}
/*-----------------------------------------------------------*/

void Default_Handler( void )
{
    M4Handoff_t * pxHandoff = ( M4Handoff_t * ) mmSHARED_M4;

    /* IPSR holds the exception number of the unexpected interrupt. */
    pxHandoff->m4_fault_pc = __get_IPSR();
    pxHandoff->m4_fault_cfsr = 0UL;
    pxHandoff->m4_state = m4hoSTATE_FAULT;
    __DSB();

    for( ; ; )
    {
    }
}
/*-----------------------------------------------------------*/

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverride-init"

__attribute__( ( section( ".isr_vector" ), used ) )
void ( * const g_pfnVectors[ 16U + startupIRQ_COUNT ] )( void ) =
{
    [ 0 ] = ( void ( * )( void ) ) &_estack,
    [ 1 ] = Reset_Handler,
    [ 2 ... 15 ] = Default_Handler,
    [ 3 ] = HardFault_Handler,
    [ 4 ] = HardFault_Handler,          /* MemManage */
    [ 5 ] = HardFault_Handler,          /* BusFault */
    [ 6 ] = HardFault_Handler,          /* UsageFault */
    [ 7 ] = 0, [ 8 ] = 0, [ 9 ] = 0, [ 10 ] = 0,
    [ 11 ] = vPortSVCHandler,
    [ 13 ] = 0,
    [ 14 ] = xPortPendSVHandler,
    [ 15 ] = xPortSysTickHandler,
    [ 16 ... ( 16U + startupIRQ_COUNT - 1U ) ] = Default_Handler,
    [ 16 + OTG_IRQn ] = OTG_IRQHandler,
    [ 16 + USBH_EHCI_IRQn ] = USBH_EHCI_IRQHandler,
};

#pragma GCC diagnostic pop
