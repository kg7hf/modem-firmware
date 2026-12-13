/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later AND MIT
 * Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
 * The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.
 */

/*
 * Blue user LED, PD11.
 */

#include <stdint.h>

#include "stm32mp1xx.h"
#include "led.h"

#define ledPORT                 GPIOD
#define ledPIN                  11UL
#define ledGPIO_MODE_OUTPUT     1UL

/*-----------------------------------------------------------*/

void vLEDInit( void )
{
    RCC->MP_AHB4ENSETR = RCC_MP_AHB4ENSETR_GPIODEN;
    __DSB();

    vLEDSet( 0UL );
    ledPORT->OTYPER &= ~( 1UL << ledPIN );
    ledPORT->PUPDR &= ~( 3UL << ( ledPIN * 2UL ) );
    ledPORT->MODER = ( ledPORT->MODER & ~( 3UL << ( ledPIN * 2UL ) ) ) | ( ledGPIO_MODE_OUTPUT << ( ledPIN * 2UL ) );
}
/*-----------------------------------------------------------*/

void vLEDSet( uint32_t ulOn )
{
    /* BSRR: low half sets, high half resets; no read-modify-write. */
    ledPORT->BSRR = ( ulOn != 0UL ) ? ( 1UL << ledPIN ) : ( 1UL << ( ledPIN + 16UL ) );
}
/*-----------------------------------------------------------*/

void vLEDToggle( void )
{
    vLEDSet( ( ledPORT->ODR & ( 1UL << ledPIN ) ) == 0UL );
}
/*-----------------------------------------------------------*/
