/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The SD host (storage/sd_host.h) on the STM32MP15: SDMMC1, polled FIFO,
 * no DMA. The card protocol is common/src/sd_card.c.
 *
 * Board wiring (TF-A fdts/stm32mp15xx-dkx.dtsi and stm32mp15-pinctrl.dtsi,
 * sdmmc1_b4_pins_a): D0-D3 on PC8-PC11, CMD on PD2, CK on PC12, all AF12,
 * push-pull, no internal pulls. The card is powered from PMIC BUCK4 (3.3 V,
 * always on), so the card cannot be power-cycled from here. No card-detect
 * line is described for the DK boards.
 *
 * Sequencing follows TF-A drivers/st/mmc/stm32_sdmmc2.c (same IP). On the
 * STM32MP1 the SDMMC FIFO is 64 bytes; hardware flow control (HWFC_EN)
 * stops the SD clock when the FIFO is full or empty, so polling cannot
 * over- or underrun.
 *
 * The kernel clock is the HSI (64 MHz), so the SD timing does not depend on
 * the PLL set-up.
 *
 * Built for both cores: the A7's stage 1 and card writer boot from and write
 * the card; once the M4 runs, the card is the M4's (settings storage), and
 * the A7 no longer touches it. On the M4 the RCC set-up is the A7's.
 */

#include <stddef.h>
#include <stdint.h>

#include "stm32mp1xx.h"
#include "storage/sd_card.h"
#include "storage/sd_host.h"

#define sdmmcREG                 SDMMC1

#define sdmmcSDMMC12SRC_HSI      ( 3UL )
#define sdmmcKERNEL_HZ           ( 64000000UL )
#define sdmmcINIT_HZ             ( 400000UL )

#define sdmmcGPIO_AF12           ( 12UL )

/* POWER.PWRCTRL. */
#define sdmmcPWR_OFF             ( 0UL )
#define sdmmcPWR_CYCLE           ( 2UL )
#define sdmmcPWR_ON              ( 3UL )

/* CMD.WAITRESP. */
#define sdmmcRESP_NONE           ( 0UL )
#define sdmmcRESP_SHORT          ( 1UL << SDMMC_CMD_WAITRESP_Pos )
#define sdmmcRESP_SHORT_NOCRC    ( 2UL << SDMMC_CMD_WAITRESP_Pos )   /* R3 (OCR) has no CRC. */
#define sdmmcRESP_LONG           ( 3UL << SDMMC_CMD_WAITRESP_Pos )

#define sdmmcBLOCKSIZE_512       ( 9UL << SDMMC_DCTRL_DBLOCKSIZE_Pos )

#define sdmmcCLEAR_ALL                                                                         \
    ( SDMMC_ICR_CCRCFAILC | SDMMC_ICR_DCRCFAILC | SDMMC_ICR_CTIMEOUTC | SDMMC_ICR_DTIMEOUTC |  \
      SDMMC_ICR_TXUNDERRC | SDMMC_ICR_RXOVERRC | SDMMC_ICR_CMDRENDC | SDMMC_ICR_CMDSENTC |     \
      SDMMC_ICR_DATAENDC | SDMMC_ICR_DHOLDC | SDMMC_ICR_DBCKENDC | SDMMC_ICR_DABORTC |         \
      SDMMC_ICR_BUSYD0ENDC | SDMMC_ICR_SDIOITC | SDMMC_ICR_ACKFAILC | SDMMC_ICR_ACKTIMEOUTC | \
      SDMMC_ICR_VSWENDC | SDMMC_ICR_CKSTOPC | SDMMC_ICR_IDMATEC | SDMMC_ICR_IDMABTCC )

#define sdmmcCMD_TIMEOUT_US      ( 10000UL )
#define sdmmcDATA_TIMEOUT_US     ( 500000UL )

/*-----------------------------------------------------------*/

static void prvPinsInit( void )
{
    static const struct
    {
        GPIO_TypeDef * pxPort;
        uint32_t ulPin;
        uint32_t ulSpeed;   /* OSPEEDR: 1 medium, 2 high. */
    } xPins[] =
    {
        { GPIOC, 8,  1 }, { GPIOC, 9, 1 }, { GPIOC, 10, 1 }, { GPIOC, 11, 1 }, /* D0-D3 */
        { GPIOD, 2,  1 },                                                      /* CMD */
        { GPIOC, 12, 2 },                                                      /* CK */
    };
    uint32_t i;

    #if defined( CORE_CA7 )
        RCC->MP_AHB4ENSETR = RCC_MP_AHB4ENSETR_GPIOCEN | RCC_MP_AHB4ENSETR_GPIODEN;
        __DSB();
    #endif

    for( i = 0; i < ( sizeof( xPins ) / sizeof( xPins[ 0 ] ) ); i++ )
    {
        GPIO_TypeDef * pxPort = xPins[ i ].pxPort;
        uint32_t ulPin = xPins[ i ].ulPin;

        pxPort->OTYPER &= ~( 1UL << ulPin );
        pxPort->PUPDR &= ~( 3UL << ( ulPin * 2UL ) );
        pxPort->OSPEEDR = ( pxPort->OSPEEDR & ~( 3UL << ( ulPin * 2UL ) ) ) | ( xPins[ i ].ulSpeed << ( ulPin * 2UL ) );
        pxPort->AFR[ ulPin / 8UL ] = ( pxPort->AFR[ ulPin / 8UL ] & ~( 0xFUL << ( ( ulPin % 8UL ) * 4UL ) ) ) |
                                     ( sdmmcGPIO_AF12 << ( ( ulPin % 8UL ) * 4UL ) );
        pxPort->MODER = ( pxPort->MODER & ~( 3UL << ( ulPin * 2UL ) ) ) | ( 2UL << ( ulPin * 2UL ) );
    }
}
/*-----------------------------------------------------------*/

uint32_t ulSDHostSetClock( uint32_t ulHz )
{
    uint32_t ulDiv = ( sdmmcKERNEL_HZ + ( 2UL * ulHz ) - 1UL ) / ( 2UL * ulHz );

    sdmmcREG->CLKCR = SDMMC_CLKCR_HWFC_EN | SDMMC_CLKCR_NEGEDGE | ( ulDiv & SDMMC_CLKCR_CLKDIV );
    return sdmmcKERNEL_HZ / ( 2UL * ulDiv );
}
/*-----------------------------------------------------------*/

int32_t lSDHostStart( void )
{
    prvPinsInit();

    #if defined( CORE_CA7 )
        /* Kernel clock from the HSI; reset the controller to a known state. */
        RCC->SDMMC12CKSELR = ( RCC->SDMMC12CKSELR & ~RCC_SDMMC12CKSELR_SDMMC12SRC ) | sdmmcSDMMC12SRC_HSI;
        RCC->MP_AHB6ENSETR = RCC_MP_AHB6ENSETR_SDMMC1EN;
        RCC->AHB6RSTSETR = RCC_AHB6RSTSETR_SDMMC1RST;
        vClockDelayUs( 2UL );
        RCC->AHB6RSTCLRR = RCC_AHB6RSTCLRR_SDMMC1RST;
        vClockDelayUs( 1000UL );
    #else
        /* On the M4 the A7 has selected the HSI and enabled the controller's
         * and the pins' MCU clocks (m4_control.c); the RCC stays the A7's.
         * Stop whatever transfer stage 1 left behind instead of a reset. */
        sdmmcREG->DCTRL = 0UL;
        sdmmcREG->CMD = 0UL;
        sdmmcREG->ICR = sdmmcCLEAR_ALL;
    #endif

    /* Power cycle, power off, clock set-up, power on (TF-A order). */
    sdmmcREG->POWER = sdmmcPWR_CYCLE;
    vClockDelayUs( 2000UL );
    sdmmcREG->POWER = sdmmcPWR_OFF;
    vClockDelayUs( 2000UL );
    ( void ) ulSDHostSetClock( sdmmcINIT_HZ );
    sdmmcREG->POWER = sdmmcPWR_ON;
    vClockDelayUs( 1000UL );   /* At least 74 clocks before the first command. */

    return 0;
}
/*-----------------------------------------------------------*/

/* Send one command. For data commands the data path must be set up first
 * (DLEN, DCTRL) and ulFlags includes SDMMC_CMD_CMDTRANS. */
static int32_t prvCommand( uint32_t ulIndex,
                           uint32_t ulArgument,
                           uint32_t ulResponse,
                           uint32_t ulFlags )
{
    uint64_t ullDeadline;
    uint32_t ulStatus;
    uint32_t ulDone = ( ulResponse == sdmmcRESP_NONE ) ? SDMMC_STA_CMDSENT : SDMMC_STA_CMDREND;

    sdmmcREG->ICR = sdmmcCLEAR_ALL & ~( SDMMC_ICR_DATAENDC | SDMMC_ICR_DBCKENDC );
    sdmmcREG->ARG = ulArgument;
    sdmmcREG->CMD = ( ulIndex & SDMMC_CMD_CMDINDEX ) | ulResponse | ulFlags | SDMMC_CMD_CPSMEN;

    ullDeadline = ullClockNowUs() + sdmmcCMD_TIMEOUT_US;

    for( ; ; )
    {
        ulStatus = sdmmcREG->STA;

        if( ( ulStatus & ulDone ) != 0UL )
        {
            return 0;
        }

        if( ( ulStatus & SDMMC_STA_CCRCFAIL ) != 0UL )
        {
            /* R3 carries no valid CRC: the response itself is fine. */
            return ( ulResponse == sdmmcRESP_SHORT_NOCRC ) ? 0 : sdERR_CRC;
        }

        if( ( ( ulStatus & SDMMC_STA_CTIMEOUT ) != 0UL ) || ( ullClockNowUs() > ullDeadline ) )
        {
            return sdERR_TIMEOUT;
        }
    }
}
/*-----------------------------------------------------------*/

int32_t lSDHostCommand( uint32_t ulIndex,
                        uint32_t ulArgument,
                        SDHostResponse_t eResponse,
                        uint32_t pulResponse[ 4 ] )
{
    static const uint32_t ulWait[] =
    {
        [ sdhostRESPONSE_NONE ] = sdmmcRESP_NONE,
        [ sdhostRESPONSE_R1 ]   = sdmmcRESP_SHORT,
        [ sdhostRESPONSE_R1B ]  = sdmmcRESP_SHORT,
        [ sdhostRESPONSE_R2 ]   = sdmmcRESP_LONG,
        [ sdhostRESPONSE_R3 ]   = sdmmcRESP_SHORT_NOCRC,
    };
    const int32_t lResult = prvCommand( ulIndex, ulArgument, ulWait[ eResponse ], 0UL );

    /* RESP1..RESP4: a short response in RESP1; a long one's bits [127:0],
     * most significant word first. */
    pulResponse[ 0 ] = sdmmcREG->RESP1;
    pulResponse[ 1 ] = sdmmcREG->RESP2;
    pulResponse[ 2 ] = sdmmcREG->RESP3;
    pulResponse[ 3 ] = sdmmcREG->RESP4;

    return lResult;
}
/*-----------------------------------------------------------*/

/* Recover the data path after an error. */
static void prvDataAbort( void )
{
    sdmmcREG->DCTRL = SDMMC_DCTRL_FIFORST;
    sdmmcREG->ICR = sdmmcCLEAR_ALL;
    ( void ) prvCommand( 12UL, 0UL, sdmmcRESP_SHORT, SDMMC_CMD_CMDSTOP );
    sdmmcREG->DCTRL = 0UL;
}
/*-----------------------------------------------------------*/

int32_t lSDHostReadBlock( uint32_t ulIndex,
                          uint32_t ulArgument,
                          void * pvBuffer )
{
    uint32_t * pulBuffer = ( uint32_t * ) pvBuffer;
    uint32_t ulWords = 0UL;
    uint32_t ulStatus;
    uint64_t ullDeadline;
    int32_t lResult;
    uint32_t i;

    sdmmcREG->DTIMER = 0xFFFFFFFFUL;
    sdmmcREG->DLEN = sdBLOCK_SIZE;
    sdmmcREG->DCTRL = sdmmcBLOCKSIZE_512 | SDMMC_DCTRL_DTDIR;
    sdmmcREG->ICR = SDMMC_ICR_DATAENDC | SDMMC_ICR_DBCKENDC;

    lResult = prvCommand( ulIndex, ulArgument, sdmmcRESP_SHORT, SDMMC_CMD_CMDTRANS );

    if( lResult != 0 )
    {
        prvDataAbort();
        return lResult;
    }

    ullDeadline = ullClockNowUs() + sdmmcDATA_TIMEOUT_US;

    for( ; ; )
    {
        ulStatus = sdmmcREG->STA;

        if( ( ulStatus & ( SDMMC_STA_RXOVERR | SDMMC_STA_DCRCFAIL | SDMMC_STA_DTIMEOUT ) ) != 0UL )
        {
            prvDataAbort();
            return ( ( ulStatus & SDMMC_STA_DCRCFAIL ) != 0UL ) ? sdERR_CRC : sdERR_DATA;
        }

        if( ( ( ulStatus & SDMMC_STA_RXFIFOHF ) != 0UL ) && ( ulWords <= ( 128UL - 8UL ) ) )
        {
            for( i = 0; i < 8UL; i++ )
            {
                pulBuffer[ ulWords++ ] = sdmmcREG->FIFO;
            }
        }
        else if( ( ulStatus & SDMMC_STA_DATAEND ) != 0UL )
        {
            /* Drain what is left below the half-full mark. */
            while( ( ulWords < 128UL ) && ( ( sdmmcREG->STA & SDMMC_STA_RXFIFOE ) == 0UL ) )
            {
                pulBuffer[ ulWords++ ] = sdmmcREG->FIFO;
            }

            break;
        }
        else if( ullClockNowUs() > ullDeadline )
        {
            prvDataAbort();
            return sdERR_DATA;
        }
    }

    sdmmcREG->ICR = sdmmcCLEAR_ALL;
    sdmmcREG->DCTRL = 0UL;

    return ( ulWords == 128UL ) ? 0 : sdERR_DATA;
}
/*-----------------------------------------------------------*/

int32_t lSDHostWriteBlock( uint32_t ulIndex,
                           uint32_t ulArgument,
                           const void * pvBuffer )
{
    const uint32_t * pulBuffer = ( const uint32_t * ) pvBuffer;
    uint32_t ulWords = 0UL;
    uint32_t ulStatus;
    uint64_t ullDeadline;
    int32_t lResult;
    uint32_t i;

    sdmmcREG->DTIMER = 0xFFFFFFFFUL;
    sdmmcREG->DLEN = sdBLOCK_SIZE;
    sdmmcREG->DCTRL = sdmmcBLOCKSIZE_512;
    sdmmcREG->ICR = SDMMC_ICR_DATAENDC | SDMMC_ICR_DBCKENDC;

    lResult = prvCommand( ulIndex, ulArgument, sdmmcRESP_SHORT, SDMMC_CMD_CMDTRANS );

    if( lResult != 0 )
    {
        prvDataAbort();
        return lResult;
    }

    ullDeadline = ullClockNowUs() + sdmmcDATA_TIMEOUT_US;

    for( ; ; )
    {
        ulStatus = sdmmcREG->STA;

        if( ( ulStatus & ( SDMMC_STA_TXUNDERR | SDMMC_STA_DCRCFAIL | SDMMC_STA_DTIMEOUT ) ) != 0UL )
        {
            prvDataAbort();
            return ( ( ulStatus & SDMMC_STA_DCRCFAIL ) != 0UL ) ? sdERR_CRC : sdERR_DATA;
        }

        if( ( ulStatus & SDMMC_STA_DATAEND ) != 0UL )
        {
            break;
        }

        if( ( ( ulStatus & SDMMC_STA_TXFIFOHE ) != 0UL ) && ( ulWords < 128UL ) )
        {
            for( i = 0; ( i < 8UL ) && ( ulWords < 128UL ); i++ )
            {
                sdmmcREG->FIFO = pulBuffer[ ulWords++ ];
            }
        }
        else if( ullClockNowUs() > ullDeadline )
        {
            prvDataAbort();
            return sdERR_DATA;
        }
    }

    sdmmcREG->ICR = sdmmcCLEAR_ALL;
    sdmmcREG->DCTRL = 0UL;

    return 0;
}
/*-----------------------------------------------------------*/
