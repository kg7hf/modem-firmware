/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later AND MIT
 * Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
 * The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.
 */

/*
 * Cortex-A7 system start-up (CMSIS convention).
 */

#include <stdint.h>

#include "stm32mp1xx.h"
#include "board.h"
#include "clock.h"

/* The boot ROM leaves the Cortex-A7 on the HSI; SystemClock_Config(),
 * called from main(), moves it to PLL1 and updates this. */
uint32_t SystemCoreClock = boardHSI_FREQUENCY_HZ;

/*-----------------------------------------------------------*/

void SystemInit( void )
{
    vMMUInit();
}
/*-----------------------------------------------------------*/

void SystemCoreClockUpdate( void )
{
    SystemCoreClock = ulClockGetMPUHz();
}
/*-----------------------------------------------------------*/
