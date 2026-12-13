/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * STPMIC1 power management IC on I2C4 (DK1/DK2 boards): just enough to read
 * and set the VDDCORE (BUCK1) voltage.
 *
 * Only the volatile control registers are written.  The PMIC's NVM (its
 * power-on defaults) is never touched, so a power cycle always brings the
 * board back to the factory voltages.
 */

#ifndef STPMIC1_H
#define STPMIC1_H

#include <stdint.h>

/* Set up I2C4 and check that the PMIC answers.  Returns 0 on success.  On
 * success *pucVersion holds the PMIC's VERSION_SR. */
int32_t lPMICInit( uint8_t * pucVersion );

/* Current VDDCORE (BUCK1) set point in millivolts, or 0 on error. */
uint32_t ulPMICGetVDDCOREmV( void );

/* Set VDDCORE (BUCK1).  Accepts 1200 to 1350 mV only (the range the DK1
 * board allows for the Cortex-A7 supply) and rounds down to the 25 mV step.
 * Returns 0 on success, after reading the value back. */
int32_t lPMICSetVDDCOREmV( uint32_t ulMillivolts );

/* Turn on LDO4, the fixed 3.3 V supply of the USB PHY (vdd_usb on the DK
 * boards), if it is off.  *pucBefore receives LDO4_ACTIVE_CR as found.
 * Returns 0 when LDO4 is on. */
int32_t lPMICEnableUSBSupply( uint8_t * pucBefore );

/* The DDR3L supplies, as found before lPMICEnableDDRSupplies(). */
typedef struct
{
    uint8_t ucBuck2;    /* BUCK2_ACTIVE_CR: vdd_ddr */
    uint8_t ucRefDDR;   /* REFDDR_CR: vref_ddr */
    uint8_t ucLDO3;     /* LDO3_ACTIVE_CR: vtt_ddr */
} PMICDDRSupplies_t;

/* Power the DK1's DDR3L: BUCK2 1.35 V (vdd_ddr), VREF_DDR on, and LDO3 as
 * the termination supply (VOUT2 / 2, sink and source), in TF-A's order with
 * 1 ms between steps.  Volatile registers only.  Returns 0 when every value
 * reads back as written. */
int32_t lPMICEnableDDRSupplies( PMICDDRSupplies_t * pxBefore );

/* Read one register of another device on the same I2C4 bus (for example
 * the STUSB1600 Type-C controller at 0x28).  lPMICInit() must have run. */
int32_t lI2C4ReadRegister( uint8_t ucDevice,
                           uint8_t ucRegister,
                           uint8_t * pucValue );

#endif /* STPMIC1_H */
