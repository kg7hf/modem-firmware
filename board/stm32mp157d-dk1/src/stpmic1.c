/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * STPMIC1 access over I2C4, polled.
 *
 * DK1/DK2 wiring (TF-A fdts/stm32mp15xx-dkx.dtsi, stm32mp15-pinctrl.dtsi):
 * PMIC at 7-bit address 0x33 on I2C4, SCL on PZ4 and SDA on PZ5, both AF6,
 * open drain with the board's pull-ups.
 *
 * Register map and BUCK1 voltage table: Linux include/linux/mfd/stpmic1.h
 * and drivers/regulator/stpmic1_regulator.c.
 */

#include <stdint.h>

#include "stm32mp1xx.h"
#include "stpmic1.h"
#include "clock.h"

#define pmicI2C_ADDRESS          ( 0x33UL )

#define pmicREG_VERSION_SR       ( 0x06U )
#define pmicREG_BUCK1_ACTIVE_CR  ( 0x20U )
#define pmicREG_LDO4_ACTIVE_CR   ( 0x28U )   /* 3.3 V fixed: USB PHY supply (vdd_usb) */
#define pmicLDO_ENABLE           ( 0x01U )

/* DDR3L supplies (DK1: vdd_ddr on BUCK2, vtt_ddr on LDO3, vref_ddr). */
#define pmicREG_BUCK2_ACTIVE_CR  ( 0x21U )
#define pmicREG_REFDDR_CR        ( 0x24U )
#define pmicREG_LDO3_ACTIVE_CR   ( 0x27U )
#define pmicBUCK2_1350MV         ( 30U )     /* BUCK2 selector for 1.35 V (datasheet table 10) */
#define pmicLDO3_DDR_VTT         ( 31U )     /* LDO3 selector: VOUT2 / 2, sink and source (table 9) */
#define pmicLDO_VSEL_SHIFT       ( 2U )
#define pmicDDR_SETTLE_US        ( 1000UL )

/* Bucks: voltage selector in bits [7:2]; bits [1:0] are enable and
 * high-power/low-power mode and are preserved. */
#define pmicBUCK_VSEL_SHIFT      ( 2U )
#define pmicBUCK_VSEL_MASK       ( 0xFCU )

/* BUCK1: selectors 5 to 36 are 725 mV + 25 mV per step. */
#define pmicBUCK1_SEL_BASE       ( 5UL )
#define pmicBUCK1_MV_BASE        ( 725UL )
#define pmicBUCK1_MV_STEP        ( 25UL )
#define pmicBUCK1_SEL_MAX_LINEAR ( 36UL )

/* Limits for VDDCORE on the DK boards (regulator-min/max-microvolt). */
#define pmicVDDCORE_MIN_MV       ( 1200UL )
#define pmicVDDCORE_MAX_MV       ( 1350UL )

/* I2C4 kernel clock: HSI (64 MHz), as TF-A sets it on the DK boards, so the
 * bus timing does not depend on the APB5 divider. */
#define pmicI2C46SRC_HSI         ( 0x2UL )

/* 100 kHz standard mode from a 64 MHz kernel clock: PRESC 15 gives a 250 ns
 * step; SCLL 5.0 us, SCLH 4.0 us, SDADEL 0.5 us, SCLDEL 1.25 us. */
#define pmicI2C_TIMINGR          ( 0xF0420F13UL )

#define pmicGPIO_AF6             ( 6UL )
#define pmicI2C_TIMEOUT_US       ( 10000UL )

/*-----------------------------------------------------------*/

static void prvPinsInit( void )
{
    uint32_t ulPin;

    RCC->MP_AHB5ENSETR = RCC_MP_AHB5ENSETR_GPIOZEN;
    __DSB();

    for( ulPin = 4UL; ulPin <= 5UL; ulPin++ )
    {
        GPIOZ->OTYPER |= ( 1UL << ulPin );                                         /* Open drain. */
        GPIOZ->OSPEEDR &= ~( 3UL << ( ulPin * 2UL ) );                             /* Low speed. */
        GPIOZ->PUPDR &= ~( 3UL << ( ulPin * 2UL ) );                               /* External pull-ups. */
        GPIOZ->AFR[ 0 ] = ( GPIOZ->AFR[ 0 ] & ~( 0xFUL << ( ulPin * 4UL ) ) ) | ( pmicGPIO_AF6 << ( ulPin * 4UL ) );
        GPIOZ->MODER = ( GPIOZ->MODER & ~( 3UL << ( ulPin * 2UL ) ) ) | ( 2UL << ( ulPin * 2UL ) );
    }
}
/*-----------------------------------------------------------*/

/* Wait for any of the ISR bits in ulMask.  Returns 0 on success, -1 on NACK,
 * bus error, arbitration loss or timeout. */
static int32_t prvWaitFlag( uint32_t ulMask )
{
    uint64_t ullDeadline = ullClockNowUs() + pmicI2C_TIMEOUT_US;
    uint32_t ulISR;

    for( ; ; )
    {
        ulISR = I2C4->ISR;

        if( ( ulISR & ( I2C_ISR_NACKF | I2C_ISR_BERR | I2C_ISR_ARLO ) ) != 0UL )
        {
            break;
        }

        if( ( ulISR & ulMask ) != 0UL )
        {
            return 0;
        }

        if( ullClockNowUs() > ullDeadline )
        {
            break;
        }
    }

    /* Recover: stop the transfer and clear the error flags. */
    if( ( I2C4->ISR & I2C_ISR_BUSY ) != 0UL )
    {
        I2C4->CR2 |= I2C_CR2_STOP;
    }

    I2C4->ICR = I2C_ICR_NACKCF | I2C_ICR_BERRCF | I2C_ICR_ARLOCF | I2C_ICR_STOPCF;
    return -1;
}
/*-----------------------------------------------------------*/

static int32_t prvReadRegisterAt( uint32_t ulAddress,
                                  uint8_t ucRegister,
                                  uint8_t * pucValue )
{
    I2C4->ICR = I2C_ICR_STOPCF | I2C_ICR_NACKCF;

    /* Write the register address, no stop. */
    I2C4->CR2 = ( ulAddress << 1 ) | ( 1UL << I2C_CR2_NBYTES_Pos ) | I2C_CR2_START;

    if( prvWaitFlag( I2C_ISR_TXIS ) != 0 )
    {
        return -1;
    }

    I2C4->TXDR = ucRegister;

    if( prvWaitFlag( I2C_ISR_TC ) != 0 )
    {
        return -1;
    }

    /* Repeated start, read one byte, then automatic stop. */
    I2C4->CR2 = ( ulAddress << 1 ) | I2C_CR2_RD_WRN | ( 1UL << I2C_CR2_NBYTES_Pos ) | I2C_CR2_AUTOEND | I2C_CR2_START;

    if( prvWaitFlag( I2C_ISR_RXNE ) != 0 )
    {
        return -1;
    }

    *pucValue = ( uint8_t ) I2C4->RXDR;

    if( prvWaitFlag( I2C_ISR_STOPF ) != 0 )
    {
        return -1;
    }

    I2C4->ICR = I2C_ICR_STOPCF;
    return 0;
}
/*-----------------------------------------------------------*/

static int32_t prvReadRegister( uint8_t ucRegister,
                                uint8_t * pucValue )
{
    return prvReadRegisterAt( pmicI2C_ADDRESS, ucRegister, pucValue );
}
/*-----------------------------------------------------------*/

int32_t lI2C4ReadRegister( uint8_t ucDevice,
                           uint8_t ucRegister,
                           uint8_t * pucValue )
{
    return prvReadRegisterAt( ucDevice, ucRegister, pucValue );
}
/*-----------------------------------------------------------*/

static int32_t prvWriteRegister( uint8_t ucRegister,
                                 uint8_t ucValue )
{
    I2C4->ICR = I2C_ICR_STOPCF | I2C_ICR_NACKCF;
    I2C4->CR2 = ( pmicI2C_ADDRESS << 1 ) | ( 2UL << I2C_CR2_NBYTES_Pos ) | I2C_CR2_AUTOEND | I2C_CR2_START;

    if( prvWaitFlag( I2C_ISR_TXIS ) != 0 )
    {
        return -1;
    }

    I2C4->TXDR = ucRegister;

    if( prvWaitFlag( I2C_ISR_TXIS ) != 0 )
    {
        return -1;
    }

    I2C4->TXDR = ucValue;

    if( prvWaitFlag( I2C_ISR_STOPF ) != 0 )
    {
        return -1;
    }

    I2C4->ICR = I2C_ICR_STOPCF;
    return 0;
}
/*-----------------------------------------------------------*/

int32_t lPMICInit( uint8_t * pucVersion )
{
    prvPinsInit();

    RCC->I2C46CKSELR = ( RCC->I2C46CKSELR & ~RCC_I2C46CKSELR_I2C46SRC ) | pmicI2C46SRC_HSI;
    RCC->MP_APB5ENSETR = RCC_MP_APB5ENSETR_I2C4EN;
    __DSB();

    /* PE = 0 resets the I2C state machine, which also recovers from a
     * transfer that an earlier image left half done. */
    I2C4->CR1 = 0UL;
    I2C4->TIMINGR = pmicI2C_TIMINGR;
    I2C4->CR1 = I2C_CR1_PE;

    return prvReadRegister( pmicREG_VERSION_SR, pucVersion );
}
/*-----------------------------------------------------------*/

uint32_t ulPMICGetVDDCOREmV( void )
{
    uint8_t ucValue;
    uint32_t ulSelector;

    if( prvReadRegister( pmicREG_BUCK1_ACTIVE_CR, &ucValue ) != 0 )
    {
        return 0UL;
    }

    ulSelector = ( ( uint32_t ) ucValue & pmicBUCK_VSEL_MASK ) >> pmicBUCK_VSEL_SHIFT;

    if( ulSelector < pmicBUCK1_SEL_BASE )
    {
        return pmicBUCK1_MV_BASE;
    }

    if( ulSelector > pmicBUCK1_SEL_MAX_LINEAR )
    {
        return 1500UL;
    }

    return pmicBUCK1_MV_BASE + ( ( ulSelector - pmicBUCK1_SEL_BASE ) * pmicBUCK1_MV_STEP );
}
/*-----------------------------------------------------------*/

int32_t lPMICSetVDDCOREmV( uint32_t ulMillivolts )
{
    uint8_t ucValue;
    uint32_t ulSelector;

    if( ( ulMillivolts < pmicVDDCORE_MIN_MV ) || ( ulMillivolts > pmicVDDCORE_MAX_MV ) )
    {
        return -1;
    }

    ulSelector = pmicBUCK1_SEL_BASE + ( ( ulMillivolts - pmicBUCK1_MV_BASE ) / pmicBUCK1_MV_STEP );

    if( prvReadRegister( pmicREG_BUCK1_ACTIVE_CR, &ucValue ) != 0 )
    {
        return -1;
    }

    ucValue = ( uint8_t ) ( ( ucValue & ~pmicBUCK_VSEL_MASK ) | ( ulSelector << pmicBUCK_VSEL_SHIFT ) );

    if( prvWriteRegister( pmicREG_BUCK1_ACTIVE_CR, ucValue ) != 0 )
    {
        return -1;
    }

    return ( ulPMICGetVDDCOREmV() == ( pmicBUCK1_MV_BASE + ( ( ulSelector - pmicBUCK1_SEL_BASE ) * pmicBUCK1_MV_STEP ) ) ) ? 0 : -1;
}
/*-----------------------------------------------------------*/

int32_t lPMICEnableUSBSupply( uint8_t * pucBefore )
{
    uint8_t ucValue;

    if( prvReadRegister( pmicREG_LDO4_ACTIVE_CR, &ucValue ) != 0 )
    {
        return -1;
    }

    *pucBefore = ucValue;

    if( ( ucValue & pmicLDO_ENABLE ) != 0U )
    {
        return 0;
    }

    /* LDO4 is a fixed 3.3 V output; only the enable bit is changed. */
    if( prvWriteRegister( pmicREG_LDO4_ACTIVE_CR, ( uint8_t ) ( ucValue | pmicLDO_ENABLE ) ) != 0 )
    {
        return -1;
    }

    if( ( prvReadRegister( pmicREG_LDO4_ACTIVE_CR, &ucValue ) != 0 ) || ( ( ucValue & pmicLDO_ENABLE ) == 0U ) )
    {
        return -1;
    }

    return 0;
}
/*-----------------------------------------------------------*/

/* Write one register, wait for the rail, and read it back. */
static int32_t prvWriteAndSettle( uint8_t ucRegister,
                                  uint8_t ucValue )
{
    uint8_t ucReadBack = 0;

    if( prvWriteRegister( ucRegister, ucValue ) != 0 )
    {
        return -1;
    }

    vClockDelayUs( pmicDDR_SETTLE_US );

    if( ( prvReadRegister( ucRegister, &ucReadBack ) != 0 ) || ( ucReadBack != ucValue ) )
    {
        return -1;
    }

    return 0;
}

int32_t lPMICEnableDDRSupplies( PMICDDRSupplies_t * pxBefore )
{
    const uint8_t ucVtt = ( uint8_t ) ( pmicLDO3_DDR_VTT << pmicLDO_VSEL_SHIFT );
    const uint8_t ucVdd = ( uint8_t ) ( ( pmicBUCK2_1350MV << pmicBUCK_VSEL_SHIFT ) | pmicLDO_ENABLE );

    if( ( prvReadRegister( pmicREG_BUCK2_ACTIVE_CR, &pxBefore->ucBuck2 ) != 0 ) ||
        ( prvReadRegister( pmicREG_REFDDR_CR, &pxBefore->ucRefDDR ) != 0 ) ||
        ( prvReadRegister( pmicREG_LDO3_ACTIVE_CR, &pxBefore->ucLDO3 ) != 0 ) )
    {
        return -1;
    }

    /* TF-A's order for DDR3 (pmic_ddr_power_init): LDO3 set up as the DDR
     * termination supply while still off; then VDD_DDR (BUCK2, 1.35 V), the
     * reference, and finally the termination. */
    if( ( prvWriteAndSettle( pmicREG_LDO3_ACTIVE_CR, ucVtt ) != 0 ) ||
        ( prvWriteAndSettle( pmicREG_BUCK2_ACTIVE_CR, ucVdd ) != 0 ) ||
        ( prvWriteAndSettle( pmicREG_REFDDR_CR, pmicLDO_ENABLE ) != 0 ) ||
        ( prvWriteAndSettle( pmicREG_LDO3_ACTIVE_CR, ( uint8_t ) ( ucVtt | pmicLDO_ENABLE ) ) != 0 ) )
    {
        return -1;
    }

    return 0;
}
/*-----------------------------------------------------------*/
