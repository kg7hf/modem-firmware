/* Modifications Copyright (C) 2026 Paul R. Decker.
 * See third_party/notices/MP1-Boot-MIT.txt for the MIT-licensed clock/gating input.
 */
// SPDX-License-Identifier: BSD-3-Clause AND MIT AND GPL-3.0-or-later
/*
 * DDR3L on the STM32MP157-DK1: supplies, controller (DWC uMCTL2) and PHY
 * (PUBL) bring-up, DQS gate training, TZC-400, MMU mapping, memory test.
 *
 * The bring-up sequence (lDDRInit() steps 1 to 8) is ST's:
 *   U-Boot drivers/ram/stm32mp1/stm32mp1_ddr.c, stm32mp1_ddr_init(),
 *   Copyright (C) 2018, STMicroelectronics - All Rights Reserved,
 *   GPL-2.0+ OR BSD-3-Clause, used here under BSD-3-Clause, as carried in
 *   4ms/stm32mp1-baremetal (dc2ec724a3).
 * Rewritten for this firmware: each register is written by name from
 * ddr3l_dk1.h instead of through U-Boot's offset tables; no interactive
 * tuning; DQS training always runs (no fixed calibration values); every wait
 * has a timeout and a failure returns an error with the register that
 * explains it, instead of panicking.  The clock-mode and AXI clock-gating
 * handling around it follows 4ms MP1-Boot (stm32mp1_ram.cc, MIT).
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met: (1) Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 * (2) Redistributions in binary form must reproduce the above copyright
 * notice, this list of conditions and the following disclaimer in the
 * documentation and/or other materials provided with the distribution.
 * (3) Neither the name of the copyright holder nor the names of its
 * contributors may be used to endorse or promote products derived from this
 * software without specific prior written permission.
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

#include <stdint.h>

#include "stm32mp1xx.h"
#include "board.h"
#include "clock.h"
#include "stpmic1.h"
#include "ddr3l_dk1.h"
#include "ddr.h"

#define ddrTIMEOUT_US              1000000UL   /* U-Boot's poll limit, 1 s */
#define ddrCLOCK_TOLERANCE_PCT     10UL

/* STAT.operating_mode and STAT.selfref_type (U-Boot stm32mp1_ddr_regs.h). */
#define ddrMODE_NORMAL             ( 1UL << DDRCTRL_STAT_OPERATING_MODE_Pos )
#define ddrMODE_SELF_REFRESH       ( 3UL << DDRCTRL_STAT_OPERATING_MODE_Pos )
#define ddrSELFREF_ASR             ( 3UL << DDRCTRL_STAT_SELFREF_TYPE_Pos )

/* INIT0.skip_dram_init = 01: the PHY, not the controller, initialises the DRAM. */
#define ddrINIT0_SKIP_DRAM_INIT    ( 1UL << DDRCTRL_INIT0_SKIP_DRAM_INIT_Pos )

#define ddrPGSR_ERRORS             ( DDRPHYC_PGSR_DTERR | DDRPHYC_PGSR_DTIERR | DDRPHYC_PGSR_DFTERR | \
                                     DDRPHYC_PGSR_RVERR | DDRPHYC_PGSR_RVEIRR )

#define ddrRCC_RESETS              ( RCC_DDRITFCR_DDRCAPBRST | RCC_DDRITFCR_DDRCAXIRST | RCC_DDRITFCR_DDRCORERST | \
                                     RCC_DDRITFCR_DPHYAPBRST | RCC_DDRITFCR_DPHYRST | RCC_DDRITFCR_DPHYCTLRST )
#define ddrRCC_CLOCKS              ( RCC_DDRITFCR_DDRC1EN | RCC_DDRITFCR_DDRC1LPEN | RCC_DDRITFCR_DDRC2EN |     \
                                     RCC_DDRITFCR_DDRC2LPEN | RCC_DDRITFCR_DDRPHYCEN | RCC_DDRITFCR_DDRPHYCLPEN | \
                                     RCC_DDRITFCR_DDRCAPBEN | RCC_DDRITFCR_DDRCAPBLPEN |                         \
                                     RCC_DDRITFCR_DDRPHYCAPBEN | RCC_DDRITFCR_DDRPHYCAPBLPEN )

/* TZC-400 (not in the CMSIS bit definitions): region 0 covers all of DDR. */
#define tzcREGION0_FILTERS_0_1     ( 0x3UL )         /* REGION_ATTRIBUTES_0.filter_en, filters 0 and 1 */
#define tzcREGION0_SECURE_RW       ( 3UL << 30 )     /* s_rd_en, s_wr_en */
#define tzcID_ACCESS_ALL           ( 0xFFFFFFFFUL )  /* non-secure read and write for every NSAID */
#define tzcGATE_OPEN_REQUEST       ( 0x3UL )         /* GATE_KEEPER.open_request, filters 0 and 1 */
#define tzcGATE_OPEN_STATUS        ( 0x3UL << 16 )   /* GATE_KEEPER.open_status */

#define ddrMAPPED_MB               ( ddrSIZE >> 20 )

/*-----------------------------------------------------------*/

/* Wait until ( *pulRegister & ulMask ) != 0; returns the last value read in
 * *pulValue, and 0, or -1 on timeout. */
static int32_t prvWaitAny( volatile uint32_t * pulRegister,
                           uint32_t ulMask,
                           uint32_t * pulValue )
{
    const uint64_t ullDeadline = ullClockNowUs() + ddrTIMEOUT_US;

    do
    {
        *pulValue = *pulRegister;

        if( ( *pulValue & ulMask ) != 0UL )
        {
            return 0;
        }
    } while( ullClockNowUs() < ullDeadline );

    return -1;
}

/* Wait until every bit of ulMask is set. */
static int32_t prvWaitAll( volatile uint32_t * pulRegister,
                           uint32_t ulMask,
                           uint32_t * pulValue )
{
    const uint64_t ullDeadline = ullClockNowUs() + ddrTIMEOUT_US;

    do
    {
        *pulValue = *pulRegister;

        if( ( *pulValue & ulMask ) == ulMask )
        {
            return 0;
        }
    } while( ullClockNowUs() < ullDeadline );

    return -1;
}

/* PIR: start a PHY sequence and wait for PGSR.IDONE (or an error bit). */
static int32_t prvPhySequence( uint32_t ulPir,
                               uint32_t * pulPGSR )
{
    DDRPHYC->PIR = ulPir | DDRPHYC_PIR_INIT;
    vClockDelayUs( 10UL );   /* 10 configuration clocks before polling */

    if( prvWaitAny( &DDRPHYC->PGSR, DDRPHYC_PGSR_IDONE | ddrPGSR_ERRORS, pulPGSR ) != 0 )
    {
        return -1;
    }

    return ( ( *pulPGSR & ddrPGSR_ERRORS ) == 0UL ) ? 0 : -1;
}

/* Quasi-dynamic register update: SWCTL.sw_done = 0, change, then
 * sw_done = 1 and wait for SWSTAT.sw_done_ack. */
static void prvSwStart( void )
{
    DDRCTRL->SWCTL &= ~DDRCTRL_SWCTL_SW_DONE;
}

static int32_t prvSwDone( uint32_t * pulDetail )
{
    DDRCTRL->SWCTL |= DDRCTRL_SWCTL_SW_DONE;
    return prvWaitAny( &DDRCTRL->SWSTAT, DDRCTRL_SWSTAT_SW_DONE_ACK, pulDetail );
}

/* STAT.operating_mode normal (or automatic self-refresh, which is normal). */
static int32_t prvWaitNormal( uint32_t * pulStat )
{
    const uint32_t ulMask = DDRCTRL_STAT_OPERATING_MODE_Msk | DDRCTRL_STAT_SELFREF_TYPE_Msk;
    const uint64_t ullDeadline = ullClockNowUs() + ddrTIMEOUT_US;

    do
    {
        *pulStat = DDRCTRL->STAT;

        if( ( ( *pulStat & DDRCTRL_STAT_OPERATING_MODE_Msk ) == ddrMODE_NORMAL ) ||
            ( ( *pulStat & ulMask ) == ( ddrMODE_SELF_REFRESH | ddrSELFREF_ASR ) ) )
        {
            return 0;
        }
    } while( ullClockNowUs() < ullDeadline );

    return -1;
}

/* Steps 1.5 and 3: the controller's and the PHY's static values. */
static void prvWriteControllerRegisters( void )
{
    /* reg */
    DDRCTRL->MSTR = DDR_MSTR;
    DDRCTRL->MRCTRL0 = DDR_MRCTRL0;
    DDRCTRL->MRCTRL1 = DDR_MRCTRL1;
    DDRCTRL->DERATEEN = DDR_DERATEEN;
    DDRCTRL->DERATEINT = DDR_DERATEINT;
    DDRCTRL->PWRCTL = DDR_PWRCTL;
    DDRCTRL->PWRTMG = DDR_PWRTMG;
    DDRCTRL->HWLPCTL = DDR_HWLPCTL;
    DDRCTRL->RFSHCTL0 = DDR_RFSHCTL0;
    DDRCTRL->RFSHCTL3 = DDR_RFSHCTL3;
    DDRCTRL->CRCPARCTL0 = DDR_CRCPARCTL0;
    DDRCTRL->ZQCTL0 = DDR_ZQCTL0;
    DDRCTRL->DFITMG0 = DDR_DFITMG0;
    DDRCTRL->DFITMG1 = DDR_DFITMG1;
    DDRCTRL->DFILPCFG0 = DDR_DFILPCFG0;
    DDRCTRL->DFIUPD0 = DDR_DFIUPD0;
    DDRCTRL->DFIUPD1 = DDR_DFIUPD1;
    DDRCTRL->DFIUPD2 = DDR_DFIUPD2;
    DDRCTRL->DFIPHYMSTR = DDR_DFIPHYMSTR;
    DDRCTRL->ODTMAP = DDR_ODTMAP;
    DDRCTRL->DBG0 = DDR_DBG0;
    DDRCTRL->DBG1 = DDR_DBG1;
    DDRCTRL->DBGCMD = DDR_DBGCMD;
    DDRCTRL->POISONCFG = DDR_POISONCFG;
    DDRCTRL->PCCFG = DDR_PCCFG;

    /* timing */
    DDRCTRL->RFSHTMG = DDR_RFSHTMG;
    DDRCTRL->DRAMTMG0 = DDR_DRAMTMG0;
    DDRCTRL->DRAMTMG1 = DDR_DRAMTMG1;
    DDRCTRL->DRAMTMG2 = DDR_DRAMTMG2;
    DDRCTRL->DRAMTMG3 = DDR_DRAMTMG3;
    DDRCTRL->DRAMTMG4 = DDR_DRAMTMG4;
    DDRCTRL->DRAMTMG5 = DDR_DRAMTMG5;
    DDRCTRL->DRAMTMG6 = DDR_DRAMTMG6;
    DDRCTRL->DRAMTMG7 = DDR_DRAMTMG7;
    DDRCTRL->DRAMTMG8 = DDR_DRAMTMG8;
    DDRCTRL->DRAMTMG14 = DDR_DRAMTMG14;
    DDRCTRL->ODTCFG = DDR_ODTCFG;

    /* map */
    DDRCTRL->ADDRMAP1 = DDR_ADDRMAP1;
    DDRCTRL->ADDRMAP2 = DDR_ADDRMAP2;
    DDRCTRL->ADDRMAP3 = DDR_ADDRMAP3;
    DDRCTRL->ADDRMAP4 = DDR_ADDRMAP4;
    DDRCTRL->ADDRMAP5 = DDR_ADDRMAP5;
    DDRCTRL->ADDRMAP6 = DDR_ADDRMAP6;
    DDRCTRL->ADDRMAP9 = DDR_ADDRMAP9;
    DDRCTRL->ADDRMAP10 = DDR_ADDRMAP10;
    DDRCTRL->ADDRMAP11 = DDR_ADDRMAP11;

    /* The PHY (PUBL) initialises the DRAM, not the controller. */
    DDRCTRL->INIT0 = ( DDRCTRL->INIT0 & ~DDRCTRL_INIT0_SKIP_DRAM_INIT_Msk ) | ddrINIT0_SKIP_DRAM_INIT;

    /* perf */
    DDRCTRL->SCHED = DDR_SCHED;
    DDRCTRL->SCHED1 = DDR_SCHED1;
    DDRCTRL->PERFHPR1 = DDR_PERFHPR1;
    DDRCTRL->PERFLPR1 = DDR_PERFLPR1;
    DDRCTRL->PERFWR1 = DDR_PERFWR1;
    DDRCTRL->PCFGR_0 = DDR_PCFGR_0;
    DDRCTRL->PCFGW_0 = DDR_PCFGW_0;
    DDRCTRL->PCFGQOS0_0 = DDR_PCFGQOS0_0;
    DDRCTRL->PCFGQOS1_0 = DDR_PCFGQOS1_0;
    DDRCTRL->PCFGWQOS0_0 = DDR_PCFGWQOS0_0;
    DDRCTRL->PCFGWQOS1_0 = DDR_PCFGWQOS1_0;
    DDRCTRL->PCFGR_1 = DDR_PCFGR_1;
    DDRCTRL->PCFGW_1 = DDR_PCFGW_1;
    DDRCTRL->PCFGQOS0_1 = DDR_PCFGQOS0_1;
    DDRCTRL->PCFGQOS1_1 = DDR_PCFGQOS1_1;
    DDRCTRL->PCFGWQOS0_1 = DDR_PCFGWQOS0_1;
    DDRCTRL->PCFGWQOS1_1 = DDR_PCFGWQOS1_1;
}

static void prvWritePhyRegisters( void )
{
    /* reg */
    DDRPHYC->PGCR = DDR_PGCR;
    DDRPHYC->ACIOCR = DDR_ACIOCR;
    DDRPHYC->DXCCR = DDR_DXCCR;
    DDRPHYC->DSGCR = DDR_DSGCR;
    DDRPHYC->DCR = DDR_DCR;
    DDRPHYC->ODTCR = DDR_ODTCR;
    DDRPHYC->ZQ0CR1 = DDR_ZQ0CR1;
    DDRPHYC->DX0GCR = DDR_DX0GCR;
    DDRPHYC->DX1GCR = DDR_DX1GCR;
    DDRPHYC->DX2GCR = DDR_DX2GCR;
    DDRPHYC->DX3GCR = DDR_DX3GCR;

    /* timing */
    DDRPHYC->PTR0 = DDR_PTR0;
    DDRPHYC->PTR1 = DDR_PTR1;
    DDRPHYC->PTR2 = DDR_PTR2;
    DDRPHYC->DTPR0 = DDR_DTPR0;
    DDRPHYC->DTPR1 = DDR_DTPR1;
    DDRPHYC->DTPR2 = DDR_DTPR2;
    DDRPHYC->MR0 = DDR_MR0;
    DDRPHYC->MR1 = DDR_MR1;
    DDRPHYC->MR2 = DDR_MR2;
    DDRPHYC->MR3 = DDR_MR3;
}
/*-----------------------------------------------------------*/

/* Region 0 of the TZC-400 (all of DDR): secure read/write and non-secure
 * read/write for every master, as MP1-Boot sets it.  Then open the gate
 * keeper for both filters (AXI ports). */
static int32_t prvOpenTZC( uint32_t * pulDetail )
{
    RCC->MP_APB5ENSETR = RCC_MP_APB5ENSETR_TZC1EN | RCC_MP_APB5ENSETR_TZC2EN;
    __DSB();

    TZC->REG_ID_ACCESSO = tzcID_ACCESS_ALL;
    TZC->REG_ATTRIBUTESO = tzcREGION0_SECURE_RW | tzcREGION0_FILTERS_0_1;
    TZC->GATE_KEEPER = tzcGATE_OPEN_REQUEST;

    return prvWaitAll( &TZC->GATE_KEEPER, tzcGATE_OPEN_STATUS, pulDetail );
}
/*-----------------------------------------------------------*/

int32_t lDDRInit( DDRReport_t * pxReport )
{
    PMICDDRSupplies_t xBefore = { 0 };
    uint32_t ulPir;
    uint64_t ullStart;

    pxReport->ulDetail = 0;
    pxReport->ulInitUs = 0;

    /* 0. Supplies and clock. */
    if( lPMICEnableDDRSupplies( &xBefore ) != 0 )
    {
        return ddrERR_PMIC;
    }

    pxReport->ucBuck2 = xBefore.ucBuck2;
    pxReport->ucRefDDR = xBefore.ucRefDDR;
    pxReport->ucLDO3 = xBefore.ucLDO3;

    pxReport->ulPLL2RHz = ulClockGetPLLHz( 2UL, 'R' );

    {
        const uint32_t ulWantHz = DDR_MEM_SPEED * 1000UL;
        const uint32_t ulSlackHz = ( ulWantHz / 100UL ) * ddrCLOCK_TOLERANCE_PCT;

        if( ( pxReport->ulPLL2RHz < ( ulWantHz - ulSlackHz ) ) || ( pxReport->ulPLL2RHz > ( ulWantHz + ulSlackHz ) ) )
        {
            return ddrERR_CLOCK;
        }
    }

    ullStart = ullClockNowUs();

    /* 1.1 Hold the whole DDR interface in reset. */
    RCC->DDRITFCR |= ddrRCC_RESETS;

    /* 1.2 Clocks on; normal clock mode during initialisation (DDRCKMOD = 0)
     * and no AXI clock gating until training is done (MP1-Boot). */
    RCC->DDRITFCR = ( RCC->DDRITFCR & ~( RCC_DDRITFCR_DDRCKMOD_Msk | RCC_DDRITFCR_AXIDCGEN ) ) | ddrRCC_CLOCKS;

    /* 1.3 PHY and its control logic out of reset, then the controller's APB. */
    RCC->DDRITFCR &= ~( RCC_DDRITFCR_DPHYRST | RCC_DDRITFCR_DPHYCTLRST );
    RCC->DDRITFCR &= ~RCC_DDRITFCR_DDRCAPBRST;

    /* 1.4 128 cycles for the end logic. */
    vClockDelayUs( 2UL );

    /* 1.5 Controller registers, with the controller stopped until the PHY is
     * ready. */
    DDRCTRL->DFIMISC &= ~DDRCTRL_DFIMISC_DFI_INIT_COMPLETE_EN;
    prvWriteControllerRegisters();

    /* 2. Controller core, AXI and PHY APB out of reset. */
    RCC->DDRITFCR &= ~( RCC_DDRITFCR_DDRCORERST | RCC_DDRITFCR_DDRCAXIRST | RCC_DDRITFCR_DPHYAPBRST );

    /* 3. PHY registers. */
    prvWritePhyRegisters();

    /* 4. The PHY's own initialisation after reset. */
    if( prvWaitAny( &DDRPHYC->PGSR, DDRPHYC_PGSR_IDONE | ddrPGSR_ERRORS, &pxReport->ulDetail ) != 0 )
    {
        return ddrERR_PHY_INIT;
    }

    /* 5. DLL reset and lock, impedance calibration, ITM reset, DRAM reset
     * (DDR3) and DRAM initialisation, done by the PHY. */
    ulPir = DDRPHYC_PIR_DLLSRST | DDRPHYC_PIR_DLLLOCK | DDRPHYC_PIR_ZCAL | DDRPHYC_PIR_ITMSRST |
            DDRPHYC_PIR_DRAMINIT | DDRPHYC_PIR_ICPC | DDRPHYC_PIR_DRAMRST;

    if( prvPhySequence( ulPir, &pxReport->ulDetail ) != 0 )
    {
        return ddrERR_PHY_INIT;
    }

    /* 6. Tell the controller the DFI initialisation is complete. */
    prvSwStart();
    DDRCTRL->DFIMISC |= DDRCTRL_DFIMISC_DFI_INIT_COMPLETE_EN;

    if( prvSwDone( &pxReport->ulDetail ) != 0 )
    {
        return ddrERR_SW_DONE;
    }

    /* 7. Normal operation. */
    if( prvWaitNormal( &pxReport->ulDetail ) != 0 )
    {
        return ddrERR_MODE;
    }

    /* 8. DQS gate training, with auto-refresh and power-down off. */
    prvSwStart();
    DDRCTRL->RFSHCTL3 |= DDRCTRL_RFSHCTL3_DIS_AUTO_REFRESH;
    DDRCTRL->PWRCTL &= ~( DDRCTRL_PWRCTL_POWERDOWN_EN | DDRCTRL_PWRCTL_SELFREF_EN );
    DDRCTRL->DFIMISC &= ~DDRCTRL_DFIMISC_DFI_INIT_COMPLETE_EN;

    if( prvSwDone( &pxReport->ulDetail ) != 0 )
    {
        return ddrERR_SW_DONE;
    }

    if( prvPhySequence( DDRPHYC_PIR_QSTRN, &pxReport->ulDetail ) != 0 )
    {
        return ddrERR_TRAINING;
    }

    /* Back to the configured refresh and power settings. */
    prvSwStart();

    if( ( DDR_RFSHCTL3 & DDRCTRL_RFSHCTL3_DIS_AUTO_REFRESH ) == 0UL )
    {
        DDRCTRL->RFSHCTL3 &= ~DDRCTRL_RFSHCTL3_DIS_AUTO_REFRESH;
    }

    DDRCTRL->PWRCTL |= ( DDR_PWRCTL & ( DDRCTRL_PWRCTL_POWERDOWN_EN | DDRCTRL_PWRCTL_SELFREF_EN ) );
    DDRCTRL->DFIMISC |= DDRCTRL_DFIMISC_DFI_INIT_COMPLETE_EN;

    if( prvSwDone( &pxReport->ulDetail ) != 0 )
    {
        return ddrERR_SW_DONE;
    }

    /* AXI ports 0 and 1 on; AXI clock gating back on (MP1-Boot). */
    DDRCTRL->PCTRL_0 |= DDRCTRL_PCTRL_0_PORT_EN;
    DDRCTRL->PCTRL_1 |= DDRCTRL_PCTRL_1_PORT_EN;
    RCC->DDRITFCR |= RCC_DDRITFCR_AXIDCGEN;

    pxReport->ulInitUs = ( uint32_t ) ( ullClockNowUs() - ullStart );

    /* Every master may now reach the DDR; then map it for the A7. */
    if( prvOpenTZC( &pxReport->ulDetail ) != 0 )
    {
        return ddrERR_TZC;
    }

    vMMUMapDDR( ddrMAPPED_MB, 0 );
    return 0;
}
/*-----------------------------------------------------------*/

const char * pcDDRErrorText( int32_t lError )
{
    switch( lError )
    {
        case 0:               return "ok";
        case ddrERR_PMIC:     return "DDR supplies (PMIC) did not read back";
        case ddrERR_CLOCK:    return "PLL2 R is not the DDR clock";
        case ddrERR_PHY_INIT: return "PHY initialisation failed (PGSR)";
        case ddrERR_SW_DONE:  return "controller register update not acknowledged (SWSTAT)";
        case ddrERR_MODE:     return "controller did not reach normal mode (STAT)";
        case ddrERR_TRAINING: return "DQS gate training failed (PGSR)";
        case ddrERR_TZC:      return "TZC-400 did not open (GATE_KEEPER)";
        default:              return "?";
    }
}
/*-----------------------------------------------------------*/

uint32_t ulDDRTest( uint32_t ulPatternBytes,
                    uint32_t * pulFirstBad )
{
    volatile uint32_t * const pulBase = ( volatile uint32_t * ) ddrBASE;
    const uint32_t ulWords = ( ( ulPatternBytes < ddrSIZE ) ? ulPatternBytes : ddrSIZE ) / 4UL;
    uint32_t ulErrors = 0;
    uint32_t ulOffset;

    *pulFirstBad = 0;

    #define ddrFAIL( pulAt )                               \
    do {                                                   \
        if( ulErrors == 0UL )                              \
        {                                                  \
            *pulFirstBad = ( uint32_t ) ( pulAt );         \
        }                                                  \
        ulErrors++;                                        \
    } while( 0 )

    /* Data bus: walking ones at one address. */
    for( uint32_t ulBit = 1UL; ulBit != 0UL; ulBit <<= 1 )
    {
        pulBase[ 0 ] = ulBit;
        __DSB();

        if( pulBase[ 0 ] != ulBit )
        {
            ddrFAIL( &pulBase[ 0 ] );
        }
    }

    /* Address bus: a pattern at every power-of-two word offset, then each
     * offset in turn written with the complement; an address line stuck or
     * shorted shows as another location changing. */
    for( ulOffset = 1UL; ulOffset < ( ddrSIZE / 4UL ); ulOffset <<= 1 )
    {
        pulBase[ ulOffset ] = 0xAAAAAAAAUL;
    }

    pulBase[ 0 ] = 0x55555555UL;
    __DSB();

    for( ulOffset = 1UL; ulOffset < ( ddrSIZE / 4UL ); ulOffset <<= 1 )
    {
        if( pulBase[ ulOffset ] != 0xAAAAAAAAUL )
        {
            ddrFAIL( &pulBase[ ulOffset ] );   /* stuck high, or aliased to 0 */
        }
    }

    for( uint32_t ulTest = 1UL; ulTest < ( ddrSIZE / 4UL ); ulTest <<= 1 )
    {
        pulBase[ ulTest ] = 0x55555555UL;
        __DSB();

        for( ulOffset = 1UL; ulOffset < ( ddrSIZE / 4UL ); ulOffset <<= 1 )
        {
            if( ( ulOffset != ulTest ) && ( pulBase[ ulOffset ] != 0xAAAAAAAAUL ) )
            {
                ddrFAIL( &pulBase[ ulOffset ] );   /* shorted to ulTest */
            }
        }

        pulBase[ ulTest ] = 0xAAAAAAAAUL;
    }

    /* Every word of the pattern region: address, then its complement. */
    for( ulOffset = 0; ulOffset < ulWords; ulOffset++ )
    {
        pulBase[ ulOffset ] = ( uint32_t ) &pulBase[ ulOffset ];
    }

    __DSB();

    for( ulOffset = 0; ulOffset < ulWords; ulOffset++ )
    {
        if( pulBase[ ulOffset ] != ( uint32_t ) &pulBase[ ulOffset ] )
        {
            ddrFAIL( &pulBase[ ulOffset ] );
        }

        pulBase[ ulOffset ] = ~( uint32_t ) &pulBase[ ulOffset ];
    }

    __DSB();

    for( ulOffset = 0; ulOffset < ulWords; ulOffset++ )
    {
        if( pulBase[ ulOffset ] != ~( uint32_t ) &pulBase[ ulOffset ] )
        {
            ddrFAIL( &pulBase[ ulOffset ] );
        }
    }

    #undef ddrFAIL

    return ulErrors;
}
