/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * STM32MP157 clock tree for bare-metal Cortex-A7 firmware.
 *
 * Without TF-A nothing sets up the clocks: the boot ROM leaves everything on
 * the 64 MHz HSI.  This file brings up the same tree TF-A uses on the DK
 * boards (fdts/stm32mp15xx-dkx.dtsi), with the Cortex-A7 at 800 MHz:
 *
 *   HSE   24 MHz oscillator, digital bypass
 *   PLL1  HSE /3 x 100          -> P 800 MHz  MPU (Cortex-A7)
 *   PLL2  HSE /3 x 66.625       -> P 266 MHz  AXI;  Q 533 GPU;  R 533 DDR
 *   PLL3  HSE /2 x 34.813       -> P 209 MHz  MCU (Cortex-M4, AHB, APB1-3)
 *                                  Q 24.6, R 11.3 MHz
 *   PLL4  HSE /4 x 99           -> P 99, Q 74.25, R 74.25 MHz (kernel clocks)
 *   AXI 266, APB4 133, APB5 66.5, MCU 209, APB1/2/3 104.5 MHz
 *   STGEN (generic timer) 24 MHz from the HSE; CKPER from the HSE
 *
 * 800 MHz needs VDDCORE at 1.35 V (it powers up at 1.2 V) and a part that is
 * rated for it: STM32MP15xD/F, which have bit 7 set in the part number OTP.
 * When either is missing the A7 runs at 650 MHz, the rating at 1.2 V.
 *
 * PLL1/PLL2 output: Fref / (DIVM + 1) x (DIVN + 1 + FRACV / 8192) / (DIVx + 1),
 * with an internal VCO at twice that (800 to 1600 MHz).  PLL3/PLL4: the same
 * formula, VCO 400 to 800 MHz, and IFRGE set for the reference range.
 *
 * Kernel clocks that the firmware already uses are left on the HSI: UART4
 * (console) and I2C4 (PMIC).  Their timing does not change when the buses
 * change speed.
 */

#include <stdint.h>

#include "stm32mp1xx.h"
#include "board.h"
#include "clock.h"
#include "stpmic1.h"

/*-----------------------------------------------------------
* Register fields without a CMSIS name, or shared by all four PLLs.
*----------------------------------------------------------*/

/* Every PLL has CR, CFGR1, CFGR2, FRACR at consecutive words, with the
 * PLL1 field layout. */
#define clkPLL_CR                ( 0U )
#define clkPLL_CFGR1             ( 1U )
#define clkPLL_CFGR2             ( 2U )
#define clkPLL_FRACR             ( 3U )

#define clkPLL_ON                RCC_PLL1CR_PLLON
#define clkPLL_RDY               RCC_PLL1CR_PLL1RDY
#define clkPLL_DIVEN_ALL         ( RCC_PLL1CR_DIVPEN | RCC_PLL1CR_DIVQEN | RCC_PLL1CR_DIVREN )

/* Clock source selector values (RM0436). */
#define clkPLL12SRC_HSE          ( 1UL )
#define clkPLL3SRC_HSE           ( 1UL )
#define clkPLL4SRC_HSE           ( 1UL )
#define clkMPUSRC_HSI            ( 0UL )
#define clkMPUSRC_HSE            ( 1UL )
#define clkMPUSRC_PLL1           ( 2UL )
#define clkMPUSRC_PLL1_MPUDIV    ( 3UL )
#define clkAXISSRC_HSI           ( 0UL )
#define clkAXISSRC_HSE           ( 1UL )
#define clkAXISSRC_PLL2          ( 2UL )
#define clkMCUSSRC_HSI           ( 0UL )
#define clkMCUSSRC_HSE           ( 1UL )
#define clkMCUSSRC_CSI           ( 2UL )
#define clkMCUSSRC_PLL3          ( 3UL )
#define clkSTGENSRC_HSI          ( 0UL )
#define clkSTGENSRC_HSE          ( 1UL )
#define clkCKPERSRC_HSE          ( 1UL )

#define clkCSI_FREQUENCY_HZ      ( 4000000UL )

/* Bus dividers (register values). */
#define clkAXIDIV_1              ( 0UL )
#define clkAPB4DIV_2             ( 1UL )
#define clkAPB5DIV_4             ( 2UL )
#define clkMCUDIV_1              ( 0UL )
#define clkAPB123DIV_2           ( 1UL )

/* STGENC_CNTCR. */
#define clkSTGENC_CNTCR_EN       ( 1UL << 0 )
#define clkSTGENC_CNTCR_HDBG     ( 1UL << 1 )

/* Part number: OTP word 1 (BSEC shadow register), bits [7:0].  Bit 7 marks
 * the 800 MHz parts (STM32MP15xD/F). */
#define clkBSEC_OTP_DATA( n )    ( *( volatile uint32_t * ) ( BSEC_BASE + 0x200UL + ( ( n ) * 4UL ) ) )
#define clkRPN_MASK              ( 0xFFUL )
#define clkRPN_800MHZ            ( 0x80UL )

#define clkVDDCORE_800MHZ_MV     ( 1350UL )
#define clkVDDCORE_RAMP_US       ( 2000UL )

#define clkHSE_TIMEOUT_US        ( 100000UL )
#define clkPLL_TIMEOUT_US        ( 200000UL )
#define clkSWITCH_TIMEOUT_US     ( 10000UL )

/*-----------------------------------------------------------*/

typedef struct
{
    uint32_t ulDivM;            /* Register values (divide by value + 1). */
    uint32_t ulDivN;
    uint32_t ulFracV;           /* 0 to 8191, 0 for an integer PLL. */
    uint32_t ulDivP;
    uint32_t ulDivQ;
    uint32_t ulDivR;
    uint32_t ulIFRange;         /* PLL3/PLL4: 0 for 4-8 MHz, 1 for 8-16 MHz. */
} PLLConfig_t;

static const PLLConfig_t xPLL1_800MHz = { 2UL, 99UL, 0UL, 0UL, 1UL, 1UL, 0UL };
static const PLLConfig_t xPLL1_650MHz = { 2UL, 80UL, 0x800UL, 0UL, 1UL, 1UL, 0UL };
static const PLLConfig_t xPLL2 = { 2UL, 65UL, 0x1400UL, 1UL, 0UL, 0UL, 0UL };
static const PLLConfig_t xPLL3 = { 1UL, 33UL, 0x1A04UL, 1UL, 16UL, 36UL, 1UL };
static const PLLConfig_t xPLL4 = { 3UL, 98UL, 0UL, 5UL, 7UL, 7UL, 0UL };

static ClockStatus_t xStatus;

/*-----------------------------------------------------------*/

static volatile uint32_t * prvPLLRegisters( uint32_t ulPLL )
{
    switch( ulPLL )
    {
        case 1UL:
            return &RCC->PLL1CR;

        case 2UL:
            return &RCC->PLL2CR;

        case 3UL:
            return &RCC->PLL3CR;

        default:
            return &RCC->PLL4CR;
    }
}
/*-----------------------------------------------------------*/

/* Spin until (*pulRegister & ulMask) == ulValue.  Returns 0, or -1 on
 * timeout. */
static int32_t prvWaitBits( volatile uint32_t * pulRegister,
                            uint32_t ulMask,
                            uint32_t ulValue,
                            uint32_t ulTimeoutUs )
{
    uint64_t ullDeadline = ullClockNowUs() + ulTimeoutUs;

    while( ( *pulRegister & ulMask ) != ulValue )
    {
        if( ullClockNowUs() > ullDeadline )
        {
            return -1;
        }
    }

    return 0;
}
/*-----------------------------------------------------------*/

/* Write a clock selection or divider register whose bit 31 reports that the
 * change has taken effect. */
static int32_t prvSetAndWaitReady( volatile uint32_t * pulRegister,
                                   uint32_t ulFieldMask,
                                   uint32_t ulValue )
{
    *pulRegister = ( *pulRegister & ~ulFieldMask ) | ulValue;
    return prvWaitBits( pulRegister, 1UL << 31, 1UL << 31, clkSWITCH_TIMEOUT_US );
}
/*-----------------------------------------------------------*/

/* The generic timer is the time base for every timeout here, so make sure
 * it runs (on whatever clock it has) before anything else. */
static void prvSystemCounterEnsureRunning( void )
{
    RCC->MP_APB5ENSETR = RCC_MP_APB5ENSETR_STGENEN;
    __DSB();

    if( ( STGENC->CNTCR & clkSTGENC_CNTCR_EN ) == 0UL )
    {
        RCC->STGENCKSELR = ( RCC->STGENCKSELR & ~RCC_STGENCKSELR_STGENSRC ) | clkSTGENSRC_HSI;
        STGENC->CNTFID0 = ulBoardHSIFrequency();
        STGENC->CNTCR = clkSTGENC_CNTCR_EN | clkSTGENC_CNTCR_HDBG;
    }

    if( __get_CNTFRQ() != STGENC->CNTFID0 )
    {
        __set_CNTFRQ( STGENC->CNTFID0 );
        __ISB();
    }
}
/*-----------------------------------------------------------*/

/* Move the STGEN to the HSE.  The counter is stopped, rescaled to the new
 * rate so time does not jump, and restarted. */
static void prvSystemCounterToHSE( void )
{
    uint64_t ullCount;
    uint32_t ulOldFrequency = STGENC->CNTFID0;

    if( ( ( RCC->STGENCKSELR & RCC_STGENCKSELR_STGENSRC ) == clkSTGENSRC_HSE ) &&
        ( ulOldFrequency == clockHSE_FREQUENCY_HZ ) )
    {
        return;
    }

    STGENC->CNTCR = 0UL;
    ullCount = ( ( uint64_t ) STGENC->CNTCVU << 32 ) | STGENC->CNTCVL;
    ullCount = ( ullCount / ( ulOldFrequency / 1000UL ) ) * ( clockHSE_FREQUENCY_HZ / 1000UL );

    RCC->STGENCKSELR = ( RCC->STGENCKSELR & ~RCC_STGENCKSELR_STGENSRC ) | clkSTGENSRC_HSE;
    STGENC->CNTCVL = ( uint32_t ) ullCount;
    STGENC->CNTCVU = ( uint32_t ) ( ullCount >> 32 );
    STGENC->CNTFID0 = clockHSE_FREQUENCY_HZ;
    STGENC->CNTCR = clkSTGENC_CNTCR_EN | clkSTGENC_CNTCR_HDBG;

    __set_CNTFRQ( clockHSE_FREQUENCY_HZ );
    __ISB();
}
/*-----------------------------------------------------------*/

static int32_t prvHSEStart( void )
{
    if( ( RCC->OCRDYR & RCC_OCRDYR_HSERDY ) != 0UL )
    {
        return 0;
    }

    /* The bypass mode can only be chosen while the HSE is off. */
    RCC->OCENSETR = RCC_OCENSETR_HSEBYP | RCC_OCENSETR_DIGBYP;
    RCC->OCENSETR = RCC_OCENSETR_HSEON;

    return prvWaitBits( &RCC->OCRDYR, RCC_OCRDYR_HSERDY, RCC_OCRDYR_HSERDY, clkHSE_TIMEOUT_US );
}
/*-----------------------------------------------------------*/

static void prvPLLStop( uint32_t ulPLL )
{
    volatile uint32_t * pulPLL = prvPLLRegisters( ulPLL );

    /* Outputs first, then the PLL itself. */
    pulPLL[ clkPLL_CR ] &= ~clkPLL_DIVEN_ALL;
    pulPLL[ clkPLL_CR ] &= ~clkPLL_ON;
    ( void ) prvWaitBits( &pulPLL[ clkPLL_CR ], clkPLL_RDY, 0UL, clkPLL_TIMEOUT_US );
}
/*-----------------------------------------------------------*/

static int32_t prvPLLStart( uint32_t ulPLL,
                            const PLLConfig_t * pxConfig )
{
    volatile uint32_t * pulPLL = prvPLLRegisters( ulPLL );

    pulPLL[ clkPLL_CFGR1 ] = ( pxConfig->ulDivN << RCC_PLL1CFGR1_DIVN_Pos ) |
                             ( pxConfig->ulDivM << RCC_PLL1CFGR1_DIVM1_Pos ) |
                             ( pxConfig->ulIFRange << RCC_PLL3CFGR1_IFRGE_Pos );
    pulPLL[ clkPLL_CFGR2 ] = ( pxConfig->ulDivP << RCC_PLL1CFGR2_DIVP_Pos ) |
                             ( pxConfig->ulDivQ << RCC_PLL1CFGR2_DIVQ_Pos ) |
                             ( pxConfig->ulDivR << RCC_PLL1CFGR2_DIVR_Pos );

    /* FRACV is taken on the 0 -> 1 edge of FRACLE. */
    pulPLL[ clkPLL_FRACR ] = 0UL;

    if( pxConfig->ulFracV != 0UL )
    {
        pulPLL[ clkPLL_FRACR ] = pxConfig->ulFracV << RCC_PLL1FRACR_FRACV_Pos;
        pulPLL[ clkPLL_FRACR ] = ( pxConfig->ulFracV << RCC_PLL1FRACR_FRACV_Pos ) | RCC_PLL1FRACR_FRACLE;
    }

    /* Lock with the outputs off, then enable them. */
    pulPLL[ clkPLL_CR ] = clkPLL_ON;

    if( prvWaitBits( &pulPLL[ clkPLL_CR ], clkPLL_RDY, clkPLL_RDY, clkPLL_TIMEOUT_US ) != 0 )
    {
        return -1;
    }

    pulPLL[ clkPLL_CR ] = clkPLL_ON | clkPLL_DIVEN_ALL;
    return 0;
}
/*-----------------------------------------------------------*/

/* Decide between 800 and 650 MHz, raising VDDCORE for 800. */
static uint32_t prvChooseMPUFrequency( void )
{
    uint32_t ulMillivolts;

    RCC->MP_APB5ENSETR = RCC_MP_APB5ENSETR_BSECEN;
    __DSB();
    xStatus.ulPartNumber = clkBSEC_OTP_DATA( 1 ) & clkRPN_MASK;

    if( lPMICInit( &xStatus.ucPMICVersion ) != 0 )
    {
        xStatus.ucPMICVersion = 0U;
        return 650000000UL;
    }

    ulMillivolts = ulPMICGetVDDCOREmV();
    xStatus.ulVDDCOREmV = ulMillivolts;

    if( ( xStatus.ulPartNumber & clkRPN_800MHZ ) == 0UL )
    {
        return 650000000UL;
    }

    if( ulMillivolts < clkVDDCORE_800MHZ_MV )
    {
        /* Raise the voltage before the frequency, and let it settle. */
        if( lPMICSetVDDCOREmV( clkVDDCORE_800MHZ_MV ) != 0 )
        {
            xStatus.ulVDDCOREmV = ulPMICGetVDDCOREmV();
            return 650000000UL;
        }

        vClockDelayUs( clkVDDCORE_RAMP_US );
        xStatus.ulVDDCOREmV = ulPMICGetVDDCOREmV();
    }

    return 800000000UL;
}
/*-----------------------------------------------------------*/

#ifdef boardDDR_IS_INITIALISED

/* Stage 2, running from DDR.  Stage 1 set this whole clock tree (with this
 * same file), and PLL2 now clocks both the DDR and the AXI bus this code is
 * fetched over: stopping it, as the full configuration below does, would
 * stop this code.  So the tree is adopted as it is, after checking that
 * every PLL is locked and every sub-system is on its PLL. */
static int32_t prvAdoptClockTree( void )
{
    xStatus.lResult = 0;
    prvSystemCounterEnsureRunning();

    RCC->MP_APB5ENSETR = RCC_MP_APB5ENSETR_BSECEN;
    __DSB();
    xStatus.ulPartNumber = clkBSEC_OTP_DATA( 1 ) & clkRPN_MASK;

    /* The PMIC driver (I2C4) is needed later (the USB supply). */
    if( lPMICInit( &xStatus.ucPMICVersion ) != 0 )
    {
        xStatus.ucPMICVersion = 0U;
    }
    else
    {
        xStatus.ulVDDCOREmV = ulPMICGetVDDCOREmV();
    }

    for( uint32_t ulPLL = 1UL; ulPLL <= 4UL; ulPLL++ )
    {
        if( ( prvPLLRegisters( ulPLL )[ clkPLL_CR ] & ( clkPLL_ON | clkPLL_RDY ) ) != ( clkPLL_ON | clkPLL_RDY ) )
        {
            xStatus.lResult = clockERR_PLL;
        }
    }

    if( ( ( RCC->MPCKSELR & RCC_MPCKSELR_MPUSRC ) != clkMPUSRC_PLL1 ) ||
        ( ( RCC->ASSCKSELR & RCC_ASSCKSELR_AXISSRC ) != clkAXISSRC_PLL2 ) ||
        ( ( RCC->MSSCKSELR & RCC_MSSCKSELR_MCUSSRC ) != clkMCUSSRC_PLL3 ) )
    {
        xStatus.lResult = clockERR_SWITCH;
    }

    xStatus.ulTargetMPUHz = ulClockGetPLLHz( 1UL, 'P' );
    SystemCoreClockUpdate();
    return xStatus.lResult;
}
#endif /* boardDDR_IS_INITIALISED */

int32_t SystemClock_Config( void )
{
    uint32_t ulPLL;

    #ifdef boardDDR_IS_INITIALISED
        ( void ) ulPLL;
        return prvAdoptClockTree();
    #endif

    xStatus.lResult = 0;

    prvSystemCounterEnsureRunning();

    if( prvHSEStart() != 0 )
    {
        xStatus.lResult = clockERR_HSE;
        return xStatus.lResult;
    }

    prvSystemCounterToHSE();

    xStatus.ulTargetMPUHz = prvChooseMPUFrequency();

    /* Run everything from the HSI while the PLLs are reprogrammed.  After a
     * debugger reload the previous image may have left them all running.
     * Set the final bus dividers first: they are safe at 64 MHz too. */
    if( ( prvSetAndWaitReady( &RCC->MPCKSELR, RCC_MPCKSELR_MPUSRC, clkMPUSRC_HSI ) != 0 ) ||
        ( prvSetAndWaitReady( &RCC->APB4DIVR, RCC_APB4DIVR_APB4DIV, clkAPB4DIV_2 ) != 0 ) ||
        ( prvSetAndWaitReady( &RCC->APB5DIVR, RCC_APB5DIVR_APB5DIV, clkAPB5DIV_4 ) != 0 ) ||
        ( prvSetAndWaitReady( &RCC->AXIDIVR, RCC_AXIDIVR_AXIDIV, clkAXIDIV_1 ) != 0 ) ||
        ( prvSetAndWaitReady( &RCC->ASSCKSELR, RCC_ASSCKSELR_AXISSRC, clkAXISSRC_HSI ) != 0 ) ||
        ( prvSetAndWaitReady( &RCC->APB1DIVR, RCC_APB1DIVR_APB1DIV, clkAPB123DIV_2 ) != 0 ) ||
        ( prvSetAndWaitReady( &RCC->APB2DIVR, RCC_APB2DIVR_APB2DIV, clkAPB123DIV_2 ) != 0 ) ||
        ( prvSetAndWaitReady( &RCC->APB3DIVR, RCC_APB3DIVR_APB3DIV, clkAPB123DIV_2 ) != 0 ) ||
        ( prvSetAndWaitReady( &RCC->MCUDIVR, RCC_MCUDIVR_MCUDIV, clkMCUDIV_1 ) != 0 ) ||
        ( prvSetAndWaitReady( &RCC->MSSCKSELR, RCC_MSSCKSELR_MCUSSRC, clkMCUSSRC_HSI ) != 0 ) )
    {
        xStatus.lResult = clockERR_SWITCH;
        return xStatus.lResult;
    }

    for( ulPLL = 1UL; ulPLL <= 4UL; ulPLL++ )
    {
        prvPLLStop( ulPLL );
    }

    /* PLL references: all from the HSE. */
    if( ( prvSetAndWaitReady( &RCC->RCK12SELR, RCC_RCK12SELR_PLL12SRC, clkPLL12SRC_HSE ) != 0 ) ||
        ( prvSetAndWaitReady( &RCC->RCK3SELR, RCC_RCK3SELR_PLL3SRC, clkPLL3SRC_HSE ) != 0 ) ||
        ( prvSetAndWaitReady( &RCC->RCK4SELR, RCC_RCK4SELR_PLL4SRC, clkPLL4SRC_HSE ) != 0 ) )
    {
        xStatus.lResult = clockERR_SWITCH;
        return xStatus.lResult;
    }

    if( ( prvPLLStart( 1UL, ( xStatus.ulTargetMPUHz == 800000000UL ) ? &xPLL1_800MHz : &xPLL1_650MHz ) != 0 ) ||
        ( prvPLLStart( 2UL, &xPLL2 ) != 0 ) ||
        ( prvPLLStart( 3UL, &xPLL3 ) != 0 ) ||
        ( prvPLLStart( 4UL, &xPLL4 ) != 0 ) )
    {
        xStatus.lResult = clockERR_PLL;
        return xStatus.lResult;
    }

    /* Switch the MPU, AXI and MCU sub-systems over to their PLLs. */
    if( ( prvSetAndWaitReady( &RCC->ASSCKSELR, RCC_ASSCKSELR_AXISSRC, clkAXISSRC_PLL2 ) != 0 ) ||
        ( prvSetAndWaitReady( &RCC->MSSCKSELR, RCC_MSSCKSELR_MCUSSRC, clkMCUSSRC_PLL3 ) != 0 ) ||
        ( prvSetAndWaitReady( &RCC->MPCKSELR, RCC_MPCKSELR_MPUSRC, clkMPUSRC_PLL1 ) != 0 ) )
    {
        xStatus.lResult = clockERR_SWITCH;
        return xStatus.lResult;
    }

    /* Common peripheral clock (ck_per) from the HSE, as TF-A sets it. */
    RCC->CPERCKSELR = ( RCC->CPERCKSELR & ~RCC_CPERCKSELR_CKPERSRC ) | clkCKPERSRC_HSE;

    SystemCoreClockUpdate();
    return xStatus.lResult;
}
/*-----------------------------------------------------------*/

const ClockStatus_t * pxClockGetStatus( void )
{
    return &xStatus;
}
/*-----------------------------------------------------------*/

uint32_t ulClockGetPLLHz( uint32_t ulPLL,
                          char cOutput )
{
    volatile uint32_t * pulPLL = prvPLLRegisters( ulPLL );
    uint32_t ulSource;
    uint32_t ulReference;
    uint32_t ulCFGR1 = pulPLL[ clkPLL_CFGR1 ];
    uint32_t ulCFGR2 = pulPLL[ clkPLL_CFGR2 ];
    uint32_t ulFracR = pulPLL[ clkPLL_FRACR ];
    uint32_t ulDivM, ulDivN, ulFracV, ulDivOut, ulEnable;
    uint64_t ullHz;

    if( ( pulPLL[ clkPLL_CR ] & clkPLL_RDY ) == 0UL )
    {
        return 0UL;
    }

    if( ulPLL <= 2UL )
    {
        ulSource = RCC->RCK12SELR & RCC_RCK12SELR_PLL12SRC;
    }
    else if( ulPLL == 3UL )
    {
        ulSource = RCC->RCK3SELR & RCC_RCK3SELR_PLL3SRC;
    }
    else
    {
        ulSource = RCC->RCK4SELR & RCC_RCK4SELR_PLL4SRC;
    }

    switch( ulSource )
    {
        case 0UL:
            ulReference = ulBoardHSIFrequency();
            break;

        case 1UL:
            ulReference = clockHSE_FREQUENCY_HZ;
            break;

        case 2UL:
            ulReference = ( ulPLL >= 3UL ) ? clkCSI_FREQUENCY_HZ : 0UL;
            break;

        default:
            ulReference = 0UL;
            break;
    }

    switch( cOutput )
    {
        case 'P':
            ulDivOut = ( ulCFGR2 & RCC_PLL1CFGR2_DIVP ) >> RCC_PLL1CFGR2_DIVP_Pos;
            ulEnable = RCC_PLL1CR_DIVPEN;
            break;

        case 'Q':
            ulDivOut = ( ulCFGR2 & RCC_PLL1CFGR2_DIVQ ) >> RCC_PLL1CFGR2_DIVQ_Pos;
            ulEnable = RCC_PLL1CR_DIVQEN;
            break;

        default:
            ulDivOut = ( ulCFGR2 & RCC_PLL1CFGR2_DIVR ) >> RCC_PLL1CFGR2_DIVR_Pos;
            ulEnable = RCC_PLL1CR_DIVREN;
            break;
    }

    if( ( pulPLL[ clkPLL_CR ] & ulEnable ) == 0UL )
    {
        return 0UL;
    }

    ulDivM = ( ulCFGR1 & RCC_PLL1CFGR1_DIVM1 ) >> RCC_PLL1CFGR1_DIVM1_Pos;
    ulDivN = ( ulCFGR1 & RCC_PLL1CFGR1_DIVN ) >> RCC_PLL1CFGR1_DIVN_Pos;
    ulFracV = ( ( ulFracR & RCC_PLL1FRACR_FRACLE ) != 0UL ) ? ( ( ulFracR & RCC_PLL1FRACR_FRACV ) >> RCC_PLL1FRACR_FRACV_Pos ) : 0UL;

    ullHz = ( uint64_t ) ulReference * ( ( ( uint64_t ) ( ulDivN + 1UL ) << 13 ) + ulFracV );
    ullHz /= ( ( uint64_t ) ( ulDivM + 1UL ) << 13 ) * ( ulDivOut + 1UL );

    return ( uint32_t ) ullHz;
}
/*-----------------------------------------------------------*/

uint32_t ulClockGetMPUHz( void )
{
    uint32_t ulDiv;

    switch( RCC->MPCKSELR & RCC_MPCKSELR_MPUSRC )
    {
        case clkMPUSRC_HSI:
            return ulBoardHSIFrequency();

        case clkMPUSRC_HSE:
            return clockHSE_FREQUENCY_HZ;

        case clkMPUSRC_PLL1:
            return ulClockGetPLLHz( 1UL, 'P' );

        default:
            ulDiv = RCC->MPCKDIVR & RCC_MPCKDIVR_MPUDIV;
            return ( ulDiv == 0UL ) ? 0UL : ( ulClockGetPLLHz( 1UL, 'P' ) >> ulDiv );
    }
}
/*-----------------------------------------------------------*/

uint32_t ulClockGetAXIHz( void )
{
    uint32_t ulHz;
    uint32_t ulDiv = RCC->AXIDIVR & RCC_AXIDIVR_AXIDIV;

    switch( RCC->ASSCKSELR & RCC_ASSCKSELR_AXISSRC )
    {
        case clkAXISSRC_HSI:
            ulHz = ulBoardHSIFrequency();
            break;

        case clkAXISSRC_HSE:
            ulHz = clockHSE_FREQUENCY_HZ;
            break;

        case clkAXISSRC_PLL2:
            ulHz = ulClockGetPLLHz( 2UL, 'P' );
            break;

        default:
            ulHz = 0UL;
            break;
    }

    /* 0 to 3 divide by 1 to 4; 4 and above divide by 4. */
    return ulHz / ( ( ulDiv > 3UL ) ? 4UL : ( ulDiv + 1UL ) );
}
/*-----------------------------------------------------------*/

uint32_t ulClockGetMCUHz( void )
{
    uint32_t ulHz;
    uint32_t ulDiv = RCC->MCUDIVR & RCC_MCUDIVR_MCUDIV;

    switch( RCC->MSSCKSELR & RCC_MSSCKSELR_MCUSSRC )
    {
        case clkMCUSSRC_HSI:
            ulHz = ulBoardHSIFrequency();
            break;

        case clkMCUSSRC_HSE:
            ulHz = clockHSE_FREQUENCY_HZ;
            break;

        case clkMCUSSRC_CSI:
            ulHz = clkCSI_FREQUENCY_HZ;
            break;

        default:
            ulHz = ulClockGetPLLHz( 3UL, 'P' );
            break;
    }

    /* Divide by 2^MCUDIV, at most 512. */
    return ulHz >> ( ( ulDiv > 9UL ) ? 9UL : ulDiv );
}
/*-----------------------------------------------------------*/

uint32_t ulClockGetAPBHz( uint32_t ulBus )
{
    uint32_t ulDiv;
    uint32_t ulHz;

    switch( ulBus )
    {
        case 1UL:
            ulDiv = RCC->APB1DIVR & RCC_APB1DIVR_APB1DIV;
            ulHz = ulClockGetMCUHz();
            break;

        case 2UL:
            ulDiv = RCC->APB2DIVR & RCC_APB2DIVR_APB2DIV;
            ulHz = ulClockGetMCUHz();
            break;

        case 3UL:
            ulDiv = RCC->APB3DIVR & RCC_APB3DIVR_APB3DIV;
            ulHz = ulClockGetMCUHz();
            break;

        case 4UL:
            ulDiv = RCC->APB4DIVR & RCC_APB4DIVR_APB4DIV;
            ulHz = ulClockGetAXIHz();
            break;

        default:
            ulDiv = RCC->APB5DIVR & RCC_APB5DIVR_APB5DIV;
            ulHz = ulClockGetAXIHz();
            break;
    }

    /* Divide by 2^DIV, at most 16. */
    return ulHz >> ( ( ulDiv > 4UL ) ? 4UL : ulDiv );
}
/*-----------------------------------------------------------*/

uint64_t ullClockNowUs( void )
{
    uint32_t ulFrequency = __get_CNTFRQ();

    if( ulFrequency == 0UL )
    {
        return 0ULL;
    }

    return ( __get_CNTPCT() * 1000000ULL ) / ulFrequency;
}
/*-----------------------------------------------------------*/

void vClockDelayUs( uint32_t ulMicroseconds )
{
    uint64_t ullEnd = ullClockNowUs() + ulMicroseconds;

    while( ullClockNowUs() < ullEnd )
    {
    }
}
/*-----------------------------------------------------------*/

uint32_t ulClockMeasureCPUHz( uint32_t ulWindowUs )
{
    uint32_t ulStartCycles, ulEndCycles;
    uint64_t ullStartTicks, ullEndTicks;
    uint32_t ulFrequency = __get_CNTFRQ();

    /* PMU: enable the counters, reset the cycle counter, count every cycle
     * (PMCR.D = 0), and turn on the cycle counter (PMCNTENSET.C). */
    boardCP15_WRITE( 0, c9, c12, 0, ( 1UL << 0 ) | ( 1UL << 2 ) );
    boardCP15_WRITE( 0, c9, c12, 1, 1UL << 31 );
    __ISB();

    ullStartTicks = __get_CNTPCT();
    ulStartCycles = boardCP15_READ( 0, c9, c13, 0 );

    do
    {
        ullEndTicks = __get_CNTPCT();
    } while( ( ( ullEndTicks - ullStartTicks ) * 1000000ULL ) < ( ( uint64_t ) ulWindowUs * ulFrequency ) );

    ulEndCycles = boardCP15_READ( 0, c9, c13, 0 );

    return ( uint32_t ) ( ( ( uint64_t ) ( ulEndCycles - ulStartCycles ) * ulFrequency ) / ( ullEndTicks - ullStartTicks ) );
}
/*-----------------------------------------------------------*/
