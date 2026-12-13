/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later AND MIT
 * Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
 * The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.
 */

/*
 * The blue user LED on the DK1/DK2 (PD11, active high; the LED the Linux
 * device tree uses as its heartbeat).
 */

#ifndef LED_H
#define LED_H

#include <stdint.h>

void vLEDInit( void );
void vLEDSet( uint32_t ulOn );
void vLEDToggle( void );

#endif /* LED_H */
