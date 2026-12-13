/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later AND MIT
 * Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
 * The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.
 */

/*
 * Cortex-A7 system start-up interface (CMSIS convention).
 *
 * The STM32MP1 CMSIS device header includes this file by name but the
 * STM32CubeMP1 release does not provide it, so the project does.
 */

#ifndef SYSTEM_STM32MP1XX_A7_H
#define SYSTEM_STM32MP1XX_A7_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Cortex-A7 clock in Hz: the HSI (64 MHz) until SystemClock_Config() runs,
 * then PLL1 (800 MHz, or 650 MHz when the part or VDDCORE does not allow
 * 800). */
extern uint32_t SystemCoreClock;

/* Called from the start-up code before main(), with .bss zeroed and the
 * FPU enabled: sets up the MMU and caches.  See system_stm32mp1xx_A7.c. */
void SystemInit( void );

/* Recompute SystemCoreClock from the RCC registers. */
void SystemCoreClockUpdate( void );

#ifdef __cplusplus
}
#endif

#endif /* SYSTEM_STM32MP1XX_A7_H */
