/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Vector table and reset handler for either core of the i.MX RT1176.
 *
 * The M7 boots from FlexSPI NOR flash (execute in place): the boot ROM reads
 * the boot header (boot_header.c) and enters Reset_Handler through the
 * vector table it names.  The M4 starts from its own TCM once the M7 has
 * copied its image there and released it (cm7/m4_start.c).
 *
 * SVC, PendSV and SysTick go straight to the FreeRTOS port; every peripheral
 * interrupt goes to Default_Handler unless it is named here (the USB
 * controllers', for TinyUSB).
 */

#include <stdint.h>

#include "chip.h"

typedef void ( * Vector_t )( void );

extern uint32_t _estack;
extern uint32_t _sidata;
extern uint32_t _sdata;
extern uint32_t _edata;
extern uint32_t _sbss;
extern uint32_t _ebss;

/* The M4's USB DMA area, zeroed like .bss (the M7's image has none). */
extern uint32_t _susb_dma __attribute__( ( weak ) );
extern uint32_t _eusb_dma __attribute__( ( weak ) );

/* C++ static constructors (linker script .init_array). */
typedef void ( * InitFunction_t )( void );
extern InitFunction_t __init_array_start[];
extern InitFunction_t __init_array_end[];

extern int main( void );
extern void SystemInit( void );
extern void SystemCoreClockUpdate( void );

/* FreeRTOS ARM_CM4F port (also the port for the RT1176's Cortex-M7, which
 * is not an r0p1 part). */
extern void vPortSVCHandler( void );
extern void xPortPendSVHandler( void );
extern void xPortSysTickHandler( void );

void Reset_Handler( void );
void Default_Handler( void ) __attribute__( ( weak ) );

/* A core's platform code may override these (cm4/m4_fault.c reports a
 * fault to the M7); the USB handlers are TinyUSB's ports (cm4/usb_port.cpp). */
void Fault_Handler( void ) __attribute__( ( weak, alias( "Default_Handler" ) ) );
void USB_OTG1_IRQHandler( void ) __attribute__( ( weak, alias( "Default_Handler" ) ) );
void USB_OTG2_IRQHandler( void ) __attribute__( ( weak, alias( "Default_Handler" ) ) );

/*-----------------------------------------------------------*/

/* NUMBER_OF_INT_VECTORS (device header) counts the 16 core vectors too. */
__attribute__( ( section( ".isr_vector" ), used ) )
const Vector_t g_vectors[ NUMBER_OF_INT_VECTORS ] =
{
    [ 0 ]                               = ( Vector_t ) &_estack,
    [ 1 ]                               = Reset_Handler,
    [ 2 ]                               = Default_Handler,   /* NMI */
    [ 3 ... 6 ]                         = Fault_Handler,     /* hard, memory, bus, usage */
    [ 7 ... 10 ]                        = Default_Handler,   /* reserved */
    [ 11 ]                              = vPortSVCHandler,
    [ 12 ... 13 ]                       = Default_Handler,   /* debug monitor, reserved */
    [ 14 ]                              = xPortPendSVHandler,
    [ 15 ]                              = xPortSysTickHandler,
    /* USB_OTG2 (135) and USB_OTG1 (136) are neighbours. */
    [ 16 ... 16 + USB_OTG2_IRQn - 1 ]   = Default_Handler,
    [ 16 + USB_OTG2_IRQn ]              = USB_OTG2_IRQHandler,
    [ 16 + USB_OTG1_IRQn ]              = USB_OTG1_IRQHandler,
    [ 16 + USB_OTG1_IRQn + 1 ... NUMBER_OF_INT_VECTORS - 1 ] = Default_Handler,
};

_Static_assert( USB_OTG1_IRQn == USB_OTG2_IRQn + 1, "the USB interrupts are neighbours" );

/*-----------------------------------------------------------*/

void Reset_Handler( void )
{
    __disable_irq();

    /* SystemInit() runs first: it stops the watchdogs the boot ROM may have
     * left running, before the copies below take any time. */
    SystemInit();

    const uint32_t * pulSource = &_sidata;

    for( uint32_t * pulDest = &_sdata; pulDest < &_edata; pulDest++ )
    {
        *pulDest = *pulSource++;
    }

    for( uint32_t * pulDest = &_sbss; pulDest < &_ebss; pulDest++ )
    {
        *pulDest = 0UL;
    }

    for( uint32_t * pulDest = &_susb_dma; pulDest < &_eusb_dma; pulDest++ )
    {
        *pulDest = 0UL;
    }

    /* After .data: SystemCoreClock is a global. */
    SystemCoreClockUpdate();

    for( InitFunction_t * pxInit = __init_array_start; pxInit < __init_array_end; pxInit++ )
    {
        ( *pxInit )();
    }

    /* Interrupts stay masked: the boot ROM may leave peripheral interrupts
     * enabled, and FreeRTOS unmasks them when the scheduler starts. */
    ( void ) main();

    for( ; ; )
    {
    }
}
/*-----------------------------------------------------------*/

/* An unexpected exception or interrupt: stop where a debugger can see it. */
void Default_Handler( void )
{
    __disable_irq();

    for( ; ; )
    {
    }
}
