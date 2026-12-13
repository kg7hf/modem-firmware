/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * DDR3L on the STM32MP157-DK1: bring-up and a memory test (stage 1).
 *
 * lDDRInit() powers the DDR (PMIC), brings up the controller and PHY with
 * ST's sequence and the DK1's values (ddr3l_dk1.h), runs DQS gate training,
 * opens the DDR in the TZC-400 for every master, and maps it (uncached) in
 * the MMU.  Then the DDR is usable at ddrBASE.
 */

#ifndef DDR_H
#define DDR_H

#include <stdint.h>

#define ddrBASE              0xC0000000UL
#define ddrSIZE              0x20000000UL   /* 512 MB */

#define ddrERR_PMIC          ( -1 )   /* DDR supplies did not read back */
#define ddrERR_CLOCK         ( -2 )   /* PLL2 R is not the DDR's 533 MHz */
#define ddrERR_PHY_INIT      ( -3 )   /* PHY initialisation: timeout or PGSR error */
#define ddrERR_SW_DONE       ( -4 )   /* quasi-dynamic register update not acknowledged */
#define ddrERR_MODE          ( -5 )   /* controller did not reach normal mode */
#define ddrERR_TRAINING      ( -6 )   /* DQS gate training: timeout or PGSR error */
#define ddrERR_TZC           ( -7 )   /* TZC-400 filters did not open */

typedef struct
{
    uint32_t ulPLL2RHz;     /* the DDR clock found */
    uint32_t ulDetail;      /* the register that explains a failure: PGSR, SWSTAT, STAT or the TZC gate keeper */
    uint8_t ucBuck2;        /* PMIC registers as found before the DDR supplies were set */
    uint8_t ucRefDDR;
    uint8_t ucLDO3;
    uint32_t ulInitUs;      /* time from the first register write to the end of training */
} DDRReport_t;

/* Returns 0, or a ddrERR_ value with pxReport->ulDetail. */
int32_t lDDRInit( DDRReport_t * pxReport );

/* Human-readable ddrERR_ value. */
const char * pcDDRErrorText( int32_t lError );

/* Memory test of the mapped DDR: data bus (walking ones), address bus (every
 * power-of-two offset over the whole 512 MB), then every word of the first
 * ulPatternBytes with an address pattern and its complement.  Returns the
 * number of failing words (0: pass); *pulFirstBad gets the first failing
 * address. */
uint32_t ulDDRTest( uint32_t ulPatternBytes,
                    uint32_t * pulFirstBad );

#endif /* DDR_H */
