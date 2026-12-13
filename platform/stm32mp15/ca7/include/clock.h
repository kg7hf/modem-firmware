/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * STM32MP157 clock tree set-up for the Cortex-A7 (no TF-A).
 */

#ifndef CLOCK_H
#define CLOCK_H

#include <stdint.h>

/* HSE on the DK1/DK2 boards: a 24 MHz oscillator in digital bypass. */
#define clockHSE_FREQUENCY_HZ    24000000UL

/* Result of SystemClock_Config(), for the start-up report. */
typedef struct
{
    int32_t lResult;            /* 0, or a negative clockERR_ value. */
    uint32_t ulPartNumber;      /* RPN from OTP word 1, bits [7:0]. */
    uint32_t ulTargetMPUHz;     /* 800 or 650 MHz, decided from the part and PMIC. */
    uint8_t ucPMICVersion;      /* 0 if the PMIC did not answer. */
    uint32_t ulVDDCOREmV;       /* VDDCORE set point after configuration. */
} ClockStatus_t;

#define clockERR_HSE            ( -1 )
#define clockERR_PLL            ( -2 )
#define clockERR_SWITCH         ( -3 )

/* Configure the clock tree: HSE, PLL1 to PLL4, MPU, AXI, MCU and APB
 * dividers, the STGEN on HSE, and VDDCORE for 800 MHz.  Safe to call over a
 * previous run of the same code (a debugger reload).  The UART4 and I2C4
 * kernel clocks stay on the HSI, so the console works throughout.  On an
 * error the A7 is left running from the HSI. */
int32_t SystemClock_Config( void );

const ClockStatus_t * pxClockGetStatus( void );

/* Bus and core clocks, computed from the RCC registers. */
uint32_t ulClockGetMPUHz( void );
uint32_t ulClockGetAXIHz( void );
uint32_t ulClockGetMCUHz( void );
uint32_t ulClockGetAPBHz( uint32_t ulBus );     /* ulBus 1 to 5. */
uint32_t ulClockGetPLLHz( uint32_t ulPLL,       /* 1 to 4. */
                          char cOutput );       /* 'P', 'Q' or 'R'. */

/* Core clock measured with the PMU cycle counter against the generic
 * timer over ulWindowUs. */
uint32_t ulClockMeasureCPUHz( uint32_t ulWindowUs );

/* Microseconds from the generic timer (STGEN).  Usable before the scheduler
 * starts. */
uint64_t ullClockNowUs( void );
void vClockDelayUs( uint32_t ulMicroseconds );

#endif /* CLOCK_H */
