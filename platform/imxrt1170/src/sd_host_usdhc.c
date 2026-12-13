/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The SD host (storage/sd_host.h) on the i.MX RT1176: uSDHC1, polled, the
 * data moved by the CPU through its buffer port (no DMA). The card protocol
 * is common/src/sd_card.c. Used by the M4 (settings storage).
 *
 * The MIMXRT1170-EVK's microSD slot (J15, schematic sheets 5, 7 and 11):
 *   CMD, CLK, D0-D3 on GPIO_SD_B1_00..05 (ALT0); 1-bit here, so D1-D3
 *     idle, pulled up;
 *   card power: SD_PWREN_B on GPIO_AD_35 (GPIO10 pin 2) drives a P-FET
 *     (Q11) with a pull-down: low = powered (the default), high = off,
 *     which gives the card a real power cycle;
 *   the slot's I/O supply NVCC_SD: SD1_VSELECT on GPIO_AD_34 (GPIO10
 *     pin 1), low = 3.3 V (the default), kept low;
 *   card detect: not connected (R136 is not fitted).
 *
 * The controller's clock root is the 24 MHz RC oscillator / 2 (24 MHz), as
 * NXP's board set-up has it: the SD timing does not depend on the PLLs.
 */

#include <stddef.h>
#include <stdint.h>

#include "chip.h"
#include "storage/sd_card.h"
#include "storage/sd_host.h"

#define usdhcREG                 USDHC1

#define usdhcCLOCK_ROOT          58U          /* CCM root USDHC1 */
#define usdhcCLOCK_GATE          117U         /* CCM LPCG USDHC1 */
#define usdhcIOMUXC_GATE         49U          /* CCM LPCG IOMUXC */
#define usdhcGPIO_GATE           51U          /* CCM LPCG GPIO */
#define usdhcBASE_HZ             24000000UL   /* root mux 0: OSC_RC_48M_DIV2 */
#define usdhcINIT_HZ             400000UL

#define usdhcMUX_ALT0            0x0U
#define usdhcMUX_GPIO10          0xAU         /* ALT10 on GPIO_AD_33..35 */
#define usdhcMUX_SION            ( 1U << 4 )
#define usdhcPAD_PULL_UP         IOMUXC_SW_PAD_CTL_PAD_PULL( 1U )   /* high drive, pull-up */
#define usdhcPAD_NO_PULL         IOMUXC_SW_PAD_CTL_PAD_PULL( 3U )   /* high drive, no pull */

#define usdhcPOWER_PIN           2U           /* GPIO10, SD_PWREN_B */
#define usdhcVSELECT_PIN         1U           /* GPIO10, SD1_VSELECT */

#define usdhcRESET_TIMEOUT_US    100000UL
#define usdhcCMD_TIMEOUT_US      100000UL
#define usdhcDATA_TIMEOUT_US     500000UL

#define usdhcWORDS_PER_BLOCK     ( sdBLOCK_SIZE / 4UL )

#define usdhcCMD_ERRORS          ( USDHC_INT_STATUS_CTOE_MASK | USDHC_INT_STATUS_CCE_MASK | USDHC_INT_STATUS_CEBE_MASK | USDHC_INT_STATUS_CIE_MASK )
#define usdhcDATA_ERRORS         ( USDHC_INT_STATUS_DTOE_MASK | USDHC_INT_STATUS_DCE_MASK | USDHC_INT_STATUS_DEBE_MASK )

/*-----------------------------------------------------------*/

static int32_t prvWaitClear( const volatile uint32_t * pulRegister,
                             uint32_t ulMask,
                             uint32_t ulTimeoutUs )
{
    const uint64_t ullDeadline = ullClockNowUs() + ulTimeoutUs;

    while( ( *pulRegister & ulMask ) != 0UL )
    {
        if( ullClockNowUs() > ullDeadline )
        {
            return sdERR_HOST;
        }
    }

    return 0;
}
/*-----------------------------------------------------------*/

static void prvSlotInit( void )
{
    static const uint32_t ulPads[] =
    {
        kIOMUXC_SW_MUX_CTL_PAD_GPIO_SD_B1_00,   /* CMD */
        kIOMUXC_SW_MUX_CTL_PAD_GPIO_SD_B1_01,   /* CLK */
        kIOMUXC_SW_MUX_CTL_PAD_GPIO_SD_B1_02,   /* D0 */
        kIOMUXC_SW_MUX_CTL_PAD_GPIO_SD_B1_03,   /* D1 */
        kIOMUXC_SW_MUX_CTL_PAD_GPIO_SD_B1_04,   /* D2 */
        kIOMUXC_SW_MUX_CTL_PAD_GPIO_SD_B1_05,   /* D3 */
    };

    CCM->LPCG[ usdhcIOMUXC_GATE ].DIRECT = CCM_LPCG_DIRECT_ON( 1U );
    CCM->LPCG[ usdhcGPIO_GATE ].DIRECT = CCM_LPCG_DIRECT_ON( 1U );

    for( size_t i = 0; i < ( sizeof( ulPads ) / sizeof( ulPads[ 0 ] ) ); i++ )
    {
        IOMUXC->SW_MUX_CTL_PAD[ ulPads[ i ] ] = usdhcMUX_ALT0 | usdhcMUX_SION;
        /* The SW_PAD_CTL index of a GPIO_SD_B1 pad equals its SW_MUX_CTL index. */
        IOMUXC->SW_PAD_CTL_PAD[ ulPads[ i ] ] = ( i == 1U ) ? usdhcPAD_NO_PULL : usdhcPAD_PULL_UP;
    }

    /* 3.3 V signalling; the card powered off, then on (a power cycle). */
    IOMUXC->SW_MUX_CTL_PAD[ kIOMUXC_SW_MUX_CTL_PAD_GPIO_AD_34 ] = usdhcMUX_GPIO10;
    IOMUXC->SW_MUX_CTL_PAD[ kIOMUXC_SW_MUX_CTL_PAD_GPIO_AD_35 ] = usdhcMUX_GPIO10;
    GPIO10->DR_CLEAR = 1UL << usdhcVSELECT_PIN;
    GPIO10->DR_SET = 1UL << usdhcPOWER_PIN;
    GPIO10->GDIR |= ( 1UL << usdhcVSELECT_PIN ) | ( 1UL << usdhcPOWER_PIN );
    vClockDelayUs( 20000UL );
    GPIO10->DR_CLEAR = 1UL << usdhcPOWER_PIN;
    vClockDelayUs( 20000UL );
}
/*-----------------------------------------------------------*/

uint32_t ulSDHostSetClock( uint32_t ulHz )
{
    /* SD clock = base / (prescaler x divisor): the prescaler 1, 2, 4 .. 256
     * (SDCLKFS 0x00, 0x01, 0x02 .. 0x80), the divisor 1..16 (DVS + 1). The
     * fastest rate not above ulHz. */
    uint32_t ulBestHz = 0UL;
    uint32_t ulBestFs = 0x80UL;
    uint32_t ulBestDvs = 0xFUL;

    for( uint32_t ulPrescaler = 1UL; ulPrescaler <= 256UL; ulPrescaler <<= 1 )
    {
        for( uint32_t ulDivisor = 1UL; ulDivisor <= 16UL; ulDivisor++ )
        {
            const uint32_t ulRate = usdhcBASE_HZ / ( ulPrescaler * ulDivisor );

            if( ( ulRate <= ulHz ) && ( ulRate > ulBestHz ) )
            {
                ulBestHz = ulRate;
                ulBestFs = ulPrescaler >> 1;
                ulBestDvs = ulDivisor - 1UL;
            }
        }
    }

    usdhcREG->SYS_CTRL = ( usdhcREG->SYS_CTRL & ~( USDHC_SYS_CTRL_SDCLKFS_MASK | USDHC_SYS_CTRL_DVS_MASK ) ) |
                         USDHC_SYS_CTRL_SDCLKFS( ulBestFs ) | USDHC_SYS_CTRL_DVS( ulBestDvs );

    /* Until the clock is stable (bounded; a failure shows at the next command). */
    const uint64_t ullDeadline = ullClockNowUs() + usdhcRESET_TIMEOUT_US;

    while( ( ( usdhcREG->PRES_STATE & USDHC_PRES_STATE_SDSTB_MASK ) == 0UL ) && ( ullClockNowUs() < ullDeadline ) )
    {
    }

    return ( ulBestHz != 0UL ) ? ulBestHz : usdhcBASE_HZ / ( 256UL * 16UL );
}
/*-----------------------------------------------------------*/

int32_t lSDHostStart( void )
{
    CCM->CLOCK_ROOT[ usdhcCLOCK_ROOT ].CONTROL = CCM_CLOCK_ROOT_CONTROL_MUX( 0U ) | CCM_CLOCK_ROOT_CONTROL_DIV( 0U );
    CCM->LPCG[ usdhcCLOCK_GATE ].DIRECT = CCM_LPCG_DIRECT_ON( 1U );
    __DSB();

    prvSlotInit();

    usdhcREG->SYS_CTRL |= USDHC_SYS_CTRL_RSTA_MASK;

    if( prvWaitClear( &usdhcREG->SYS_CTRL, USDHC_SYS_CTRL_RSTA_MASK, usdhcRESET_TIMEOUT_US ) != 0 )
    {
        return sdERR_HOST;
    }

    /* 1-bit bus, little-endian buffer, no DMA, the longest data timeout;
     * every status this driver polls enabled (a status bit is set only if
     * enabled); a 512-byte block per buffer-ready. */
    usdhcREG->PROT_CTRL = ( usdhcREG->PROT_CTRL & ~( USDHC_PROT_CTRL_DTW_MASK | USDHC_PROT_CTRL_EMODE_MASK ) ) | USDHC_PROT_CTRL_EMODE( 2U );
    usdhcREG->MIX_CTRL &= ~( USDHC_MIX_CTRL_DMAEN_MASK | USDHC_MIX_CTRL_BCEN_MASK | USDHC_MIX_CTRL_AC12EN_MASK | USDHC_MIX_CTRL_AC23EN_MASK |
                             USDHC_MIX_CTRL_MSBSEL_MASK | USDHC_MIX_CTRL_DDR_EN_MASK );
    usdhcREG->SYS_CTRL = ( usdhcREG->SYS_CTRL & ~USDHC_SYS_CTRL_DTOCV_MASK ) | USDHC_SYS_CTRL_DTOCV( 0xFU );
    usdhcREG->WTMK_LVL = USDHC_WTMK_LVL_RD_WML( usdhcWORDS_PER_BLOCK ) | USDHC_WTMK_LVL_WR_WML( usdhcWORDS_PER_BLOCK );
    usdhcREG->INT_SIGNAL_EN = 0UL;
    usdhcREG->INT_STATUS_EN = USDHC_INT_STATUS_EN_CCSEN_MASK | USDHC_INT_STATUS_EN_TCSEN_MASK | USDHC_INT_STATUS_EN_BWRSEN_MASK |
                              USDHC_INT_STATUS_EN_BRRSEN_MASK | USDHC_INT_STATUS_EN_CTOESEN_MASK | USDHC_INT_STATUS_EN_CCESEN_MASK |
                              USDHC_INT_STATUS_EN_CEBESEN_MASK | USDHC_INT_STATUS_EN_CIESEN_MASK | USDHC_INT_STATUS_EN_DTOESEN_MASK |
                              USDHC_INT_STATUS_EN_DCESEN_MASK | USDHC_INT_STATUS_EN_DEBESEN_MASK;
    usdhcREG->INT_STATUS = 0xFFFFFFFFUL;

    ( void ) ulSDHostSetClock( usdhcINIT_HZ );

    /* 80 clocks to the card before its first command. */
    usdhcREG->SYS_CTRL |= USDHC_SYS_CTRL_INITA_MASK;

    return prvWaitClear( &usdhcREG->SYS_CTRL, USDHC_SYS_CTRL_INITA_MASK, usdhcRESET_TIMEOUT_US );
}
/*-----------------------------------------------------------*/

/* Reset the command and data lines after an error. */
static void prvRecover( void )
{
    usdhcREG->SYS_CTRL |= USDHC_SYS_CTRL_RSTC_MASK | USDHC_SYS_CTRL_RSTD_MASK;
    ( void ) prvWaitClear( &usdhcREG->SYS_CTRL, USDHC_SYS_CTRL_RSTC_MASK | USDHC_SYS_CTRL_RSTD_MASK, usdhcRESET_TIMEOUT_US );
    usdhcREG->INT_STATUS = 0xFFFFFFFFUL;
}
/*-----------------------------------------------------------*/

/* Issue one command; for a data command the data phase follows. Waits for
 * the command's completion only. */
static int32_t prvIssue( uint32_t ulIndex,
                         uint32_t ulArgument,
                         SDHostResponse_t eResponse,
                         int32_t lDataDirection )   /* 0 none, 1 read, -1 write */
{
    static const uint32_t ulTypes[] =
    {
        [ sdhostRESPONSE_NONE ] = USDHC_CMD_XFR_TYP_RSPTYP( 0U ),
        [ sdhostRESPONSE_R1 ]   = USDHC_CMD_XFR_TYP_RSPTYP( 2U ) | USDHC_CMD_XFR_TYP_CCCEN_MASK | USDHC_CMD_XFR_TYP_CICEN_MASK,
        [ sdhostRESPONSE_R1B ]  = USDHC_CMD_XFR_TYP_RSPTYP( 3U ) | USDHC_CMD_XFR_TYP_CCCEN_MASK | USDHC_CMD_XFR_TYP_CICEN_MASK,
        [ sdhostRESPONSE_R2 ]   = USDHC_CMD_XFR_TYP_RSPTYP( 1U ) | USDHC_CMD_XFR_TYP_CCCEN_MASK,
        [ sdhostRESPONSE_R3 ]   = USDHC_CMD_XFR_TYP_RSPTYP( 2U ),
    };
    const uint32_t ulInhibit = ( ( lDataDirection != 0 ) || ( eResponse == sdhostRESPONSE_R1B ) ) ?
                               ( USDHC_PRES_STATE_CIHB_MASK | USDHC_PRES_STATE_CDIHB_MASK ) : USDHC_PRES_STATE_CIHB_MASK;

    if( prvWaitClear( &usdhcREG->PRES_STATE, ulInhibit, usdhcCMD_TIMEOUT_US ) != 0 )
    {
        prvRecover();
        return sdERR_STATE;
    }

    usdhcREG->INT_STATUS = 0xFFFFFFFFUL;
    usdhcREG->CMD_ARG = ulArgument;

    uint32_t ulMix = usdhcREG->MIX_CTRL & ~( USDHC_MIX_CTRL_DTDSEL_MASK | USDHC_MIX_CTRL_BCEN_MASK | USDHC_MIX_CTRL_MSBSEL_MASK );
    uint32_t ulTransfer = USDHC_CMD_XFR_TYP_CMDINX( ulIndex ) | ulTypes[ eResponse ];

    if( lDataDirection != 0 )
    {
        usdhcREG->BLK_ATT = USDHC_BLK_ATT_BLKSIZE( sdBLOCK_SIZE ) | USDHC_BLK_ATT_BLKCNT( 1U );
        ulTransfer |= USDHC_CMD_XFR_TYP_DPSEL_MASK;
        ulMix |= ( lDataDirection > 0 ) ? USDHC_MIX_CTRL_DTDSEL_MASK : 0UL;
    }

    usdhcREG->MIX_CTRL = ulMix;
    usdhcREG->CMD_XFR_TYP = ulTransfer;

    const uint64_t ullDeadline = ullClockNowUs() + usdhcCMD_TIMEOUT_US;

    for( ; ; )
    {
        const uint32_t ulStatus = usdhcREG->INT_STATUS;

        if( ( ulStatus & usdhcCMD_ERRORS ) != 0UL )
        {
            prvRecover();
            return ( ( ulStatus & USDHC_INT_STATUS_CTOE_MASK ) != 0UL ) ? sdERR_TIMEOUT : sdERR_CRC;
        }

        if( ( ulStatus & USDHC_INT_STATUS_CC_MASK ) != 0UL )
        {
            usdhcREG->INT_STATUS = USDHC_INT_STATUS_CC_MASK;
            return 0;
        }

        if( ullClockNowUs() > ullDeadline )
        {
            prvRecover();
            return sdERR_TIMEOUT;
        }
    }
}
/*-----------------------------------------------------------*/

/* Until the transfer (or an R1b command's busy) ends. */
static int32_t prvWaitTransferComplete( uint32_t ulTimeoutUs )
{
    const uint64_t ullDeadline = ullClockNowUs() + ulTimeoutUs;

    for( ; ; )
    {
        const uint32_t ulStatus = usdhcREG->INT_STATUS;

        if( ( ulStatus & usdhcDATA_ERRORS ) != 0UL )
        {
            return ( ( ulStatus & USDHC_INT_STATUS_DCE_MASK ) != 0UL ) ? sdERR_CRC : sdERR_DATA;
        }

        if( ( ulStatus & USDHC_INT_STATUS_TC_MASK ) != 0UL )
        {
            usdhcREG->INT_STATUS = USDHC_INT_STATUS_TC_MASK;
            return 0;
        }

        if( ullClockNowUs() > ullDeadline )
        {
            return sdERR_DATA;
        }
    }
}
/*-----------------------------------------------------------*/

int32_t lSDHostCommand( uint32_t ulIndex,
                        uint32_t ulArgument,
                        SDHostResponse_t eResponse,
                        uint32_t pulResponse[ 4 ] )
{
    /* An R1b command's busy is not waited for here (no transfer-complete
     * comes for it without data): the controller holds its data-inhibit
     * while the card is busy, which the next data command waits out, and
     * the card driver polls CMD13 for the transfer state anyway. */
    const int32_t lResult = prvIssue( ulIndex, ulArgument, eResponse, 0 );

    const uint32_t ulR0 = usdhcREG->CMD_RSP0;
    const uint32_t ulR1 = usdhcREG->CMD_RSP1;
    const uint32_t ulR2 = usdhcREG->CMD_RSP2;
    const uint32_t ulR3 = usdhcREG->CMD_RSP3;

    if( eResponse == sdhostRESPONSE_R2 )
    {
        /* The controller keeps bits [127:8] (no CRC) in RSP3..RSP0, RSP0
         * holding [39:8]: shift them back into place, most significant
         * word first. */
        pulResponse[ 0 ] = ( ulR3 << 8 ) | ( ulR2 >> 24 );
        pulResponse[ 1 ] = ( ulR2 << 8 ) | ( ulR1 >> 24 );
        pulResponse[ 2 ] = ( ulR1 << 8 ) | ( ulR0 >> 24 );
        pulResponse[ 3 ] = ulR0 << 8;
    }
    else
    {
        pulResponse[ 0 ] = ulR0;
        pulResponse[ 1 ] = 0UL;
        pulResponse[ 2 ] = 0UL;
        pulResponse[ 3 ] = 0UL;
    }

    return lResult;
}
/*-----------------------------------------------------------*/

/* After a failed data transfer: the lines reset, and the card told to stop
 * (CMD12) in case it is still in its data state. */
static void prvDataAbort( void )
{
    uint32_t ulIgnored[ 4 ];

    prvRecover();
    ( void ) lSDHostCommand( 12UL, 0UL, sdhostRESPONSE_R1B, ulIgnored );
}
/*-----------------------------------------------------------*/

static int32_t prvWaitBuffer( uint32_t ulReady )
{
    const uint64_t ullDeadline = ullClockNowUs() + usdhcDATA_TIMEOUT_US;

    for( ; ; )
    {
        const uint32_t ulStatus = usdhcREG->INT_STATUS;

        if( ( ulStatus & usdhcDATA_ERRORS ) != 0UL )
        {
            return ( ( ulStatus & USDHC_INT_STATUS_DCE_MASK ) != 0UL ) ? sdERR_CRC : sdERR_DATA;
        }

        if( ( ulStatus & ulReady ) != 0UL )
        {
            usdhcREG->INT_STATUS = ulReady;
            return 0;
        }

        if( ullClockNowUs() > ullDeadline )
        {
            return sdERR_DATA;
        }
    }
}
/*-----------------------------------------------------------*/

int32_t lSDHostReadBlock( uint32_t ulIndex,
                          uint32_t ulArgument,
                          void * pvBuffer )
{
    uint32_t * pulBuffer = ( uint32_t * ) pvBuffer;
    int32_t lResult = prvIssue( ulIndex, ulArgument, sdhostRESPONSE_R1, 1 );

    if( lResult != 0 )
    {
        return lResult;
    }

    lResult = prvWaitBuffer( USDHC_INT_STATUS_BRR_MASK );

    if( lResult == 0 )
    {
        for( uint32_t i = 0; i < usdhcWORDS_PER_BLOCK; i++ )
        {
            pulBuffer[ i ] = usdhcREG->DATA_BUFF_ACC_PORT;
        }

        lResult = prvWaitTransferComplete( usdhcDATA_TIMEOUT_US );
    }

    if( lResult != 0 )
    {
        prvDataAbort();
    }

    return lResult;
}
/*-----------------------------------------------------------*/

int32_t lSDHostWriteBlock( uint32_t ulIndex,
                           uint32_t ulArgument,
                           const void * pvBuffer )
{
    const uint32_t * pulBuffer = ( const uint32_t * ) pvBuffer;
    int32_t lResult = prvIssue( ulIndex, ulArgument, sdhostRESPONSE_R1, -1 );

    if( lResult != 0 )
    {
        return lResult;
    }

    lResult = prvWaitBuffer( USDHC_INT_STATUS_BWR_MASK );

    if( lResult == 0 )
    {
        for( uint32_t i = 0; i < usdhcWORDS_PER_BLOCK; i++ )
        {
            usdhcREG->DATA_BUFF_ACC_PORT = pulBuffer[ i ];
        }

        lResult = prvWaitTransferComplete( usdhcDATA_TIMEOUT_US );
    }

    if( lResult != 0 )
    {
        prvDataAbort();
    }

    return lResult;
}
/*-----------------------------------------------------------*/
