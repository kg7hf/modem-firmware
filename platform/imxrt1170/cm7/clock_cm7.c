/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The i.MX RT1176 Cortex-M7 at 996 MHz (its 1 GHz rating), from SystemInit:
 * before .data and .bss are set up, so this touches no globals.
 *
 * The sequence is NXP's for the MIMXRT1170-EVK (the SDK's BOARD_BootClockRUN
 * for the M7 core), in register form:
 *   1. the DCDC in its run configuration (continuous mode), and VDD_SOC
 *      raised to 1.125 V (1.15 V where the fuses ask for it) - the
 *      overdrive level the M7 needs above 800 MHz;
 *   2. forward body bias on the M7's well, unless the fuses say not;
 *   3. the M7 parked on the 24 MHz RC oscillator while its PLL changes;
 *   4. the PLL regulator on (the analog interface's LDO, then the PLLs'
 *      voltage reference);
 *   5. the ARM PLL at 24 MHz x 166 / 4 = 996 MHz, and the M7 onto it.
 *
 * The console (LPUART1), the time base (GPT1) and the SDRAM controller have
 * clock roots of their own, untouched here; the bus clock stays as the boot
 * ROM set it. The M4's clock (392.7 MHz from SYS_PLL3's PFD3) is set by the
 * M7 when it starts the M4.
 */

#include <stdint.h>

#include "chip.h"

#define clockCCM_ROOT_M7                0U
#define clockM7_MUX_OSC_RC_48M_DIV2     0U
#define clockM7_MUX_ARM_PLL             4U

#define clockARM_PLL_LOOP_DIV           166U    /* 24 MHz x 166 / (2 x 2) = 996 MHz */
#define clockARM_PLL_POST_DIV2          0U      /* POST_DIV_SEL 0: divide by 2 */

#define clockDCDC_1P125V                21U     /* 0.6 V + n x 25 mV */
#define clockDCDC_1P15V                 22U

#define clockAI_LDO_CTRL0               0x0U    /* analog interface: the PHY LDO's CTRL0 */
#define clockAI_LDO_LINREG_EN           0x1U
#define clockAI_LDO_LIMIT_EN            0x4U
#define clockAI_LDO_OUTPUT_TRG( x )     ( ( ( uint32_t ) ( x ) << 4U ) & 0x1F0U )

/* The SDK's private PMU_BIAS_CTRL fields (fsl_pmu.c). */
#define clockBIAS_VOLTAGE_THRESHOLD     0x2U
#define clockBIAS_PULL_DOWN_OPTION      0x1000U
#define clockBIAS_PW_LVL_MASK           0xF000000U
#define clockBIAS_PW_LVL( x )           ( ( ( uint32_t ) ( x ) << 24U ) & clockBIAS_PW_LVL_MASK )
#define clockBIAS_NW_LVL_MASK           0xF0000000U
#define clockBIAS_NW_LVL( x )           ( ( ( uint32_t ) ( x ) << 28U ) & clockBIAS_NW_LVL_MASK )

/* At least `us` microseconds at up to 1 GHz (a loop iteration takes at
 * least one cycle), whatever the clock is now. */
static void prvDelayUs( uint32_t us )
{
    for( volatile uint32_t ulCount = us * 1000UL; ulCount != 0UL; ulCount-- )
    {
    }
}

static void prvDcdcRun( void )
{
    /* DCDC_BootIntoDCM: continuous-conduction mode for run. */
    DCDC->REG0 &= ~( DCDC_REG0_PWD_ZCD_MASK | DCDC_REG0_PWD_CMP_OFFSET_MASK );
    DCDC->REG1 &= ~DCDC_REG1_RLOAD_REG_EN_LPSR_MASK;
    DCDC->REG1 |= DCDC_REG1_DM_CTRL_MASK;
    DCDC->REG2 = ( DCDC->REG2 & ~DCDC_REG2_LOOPCTRL_EN_RCSCALE_MASK ) | DCDC_REG2_LOOPCTRL_EN_RCSCALE( 0x5U );
    DCDC->REG3 &= ~( DCDC_REG3_DISABLE_IDLE_SKIP_MASK | DCDC_REG3_DISABLE_PULSE_SKIP_MASK );
    DCDC->REG3 |= DCDC_REG3_ENABLE_FF_MASK;

    /* VDD_SOC to the overdrive level (the SDK's fuse test for 1.15 V). */
    const uint32_t ulTarget = ( ( OCOTP->FUSEN[ 16 ].FUSE == 0x57AC5969UL ) && ( ( OCOTP->FUSEN[ 17 ].FUSE & 0xFFUL ) == 0x0BUL ) ) ? clockDCDC_1P15V : clockDCDC_1P125V;

    DCDC->REG3 &= ~DCDC_REG3_VDD1P0CTRL_DISABLE_STEP_MASK;
    DCDC->CTRL1 = ( DCDC->CTRL1 & ~DCDC_CTRL1_VDD1P0CTRL_TRG_MASK ) | DCDC_CTRL1_VDD1P0CTRL_TRG( ulTarget );

    while( ( DCDC->REG0 & DCDC_REG0_STS_DC_OK_MASK ) == 0UL )
    {
    }
}

static void prvBodyBiasM7( void )
{
    if( ( ( OCOTP->FUSEN[ 7 ].FUSE & 0x10UL ) >> 4U ) == 1UL )
    {
        return; /* the part asks for no forward body bias */
    }

    uint32_t ulBias = ANADIG_PMU->PMU_BIAS_CTRL;
    ulBias &= ~( clockBIAS_NW_LVL_MASK | clockBIAS_PW_LVL_MASK | ANADIG_PMU_PMU_BIAS_CTRL_WB_CFG_1P8_MASK );
    ulBias |= clockBIAS_NW_LVL( 1U ) | clockBIAS_PW_LVL( 1U ) | clockBIAS_PULL_DOWN_OPTION | clockBIAS_VOLTAGE_THRESHOLD;
    ANADIG_PMU->PMU_BIAS_CTRL = ulBias;

    uint32_t ulBias2 = ANADIG_PMU->PMU_BIAS_CTRL2;
    ulBias2 &= ~ANADIG_PMU_PMU_BIAS_CTRL2_WB_PWR_SW_EN_1P8_MASK;
    ulBias2 |= ANADIG_PMU_PMU_BIAS_CTRL2_WB_PWR_SW_EN_1P8( 1U ) | ANADIG_PMU_PMU_BIAS_CTRL2_WB_EN_MASK;
    ANADIG_PMU->PMU_BIAS_CTRL2 = ulBias2;

    while( ( ANADIG_PMU->PMU_BIAS_CTRL2 & ANADIG_PMU_PMU_BIAS_CTRL2_WB_OK_MASK ) == 0UL )
    {
    }
}

/* One write through the analog interface to the PHY LDO (ANATOP_AI_Write). */
static void prvLdoWrite( uint32_t ulAddress, uint32_t ulData )
{
    ANADIG_MISC->VDDSOC_AI_CTRL &= ~ANADIG_MISC_VDDSOC_AI_CTRL_VDDSOC_AIRWB_MASK;
    ANADIG_MISC->VDDSOC_AI_CTRL = ( ANADIG_MISC->VDDSOC_AI_CTRL & ~ANADIG_MISC_VDDSOC_AI_CTRL_VDDSOC_AI_ADDR_MASK ) |
                                  ( ( ulAddress << ANADIG_MISC_VDDSOC_AI_CTRL_VDDSOC_AI_ADDR_SHIFT ) & ANADIG_MISC_VDDSOC_AI_CTRL_VDDSOC_AI_ADDR_MASK );
    ANADIG_MISC->VDDSOC_AI_WDATA = ulData;
    ANADIG_PMU->PMU_LDO_PLL ^= ANADIG_PMU_PMU_LDO_PLL_LDO_PLL_AI_TOGGLE_MASK;
}

/* PMU_StaticEnablePllLdo: the regulator the PLLs run from, then their
 * voltage reference. */
static void prvPllLdoOn( void )
{
    if( ( ANADIG_PMU->PMU_REF_CTRL & ANADIG_PMU_PMU_REF_CTRL_EN_PLL_VOL_REF_BUFFER_MASK ) != 0UL )
    {
        return; /* already on (the boot ROM may have done it) */
    }

    prvLdoWrite( clockAI_LDO_CTRL0, clockAI_LDO_OUTPUT_TRG( 0x10U ) | clockAI_LDO_LINREG_EN | clockAI_LDO_LIMIT_EN );
    prvDelayUs( 100U );
    /* The current limit off once stable: less ARM PLL jitter when cold. */
    prvLdoWrite( clockAI_LDO_CTRL0, clockAI_LDO_OUTPUT_TRG( 0x10U ) | clockAI_LDO_LINREG_EN );
    ANADIG_PMU->PMU_REF_CTRL |= ANADIG_PMU_PMU_REF_CTRL_EN_PLL_VOL_REF_BUFFER_MASK;
}

/* CLOCK_InitArmPll: power down, configure, power up with the ring held,
 * release it, wait for lock, then enable and ungate the output. */
static void prvArmPll996( void )
{
    uint32_t ulControl = ANADIG_PLL->ARM_PLL_CTRL & ~ANADIG_PLL_ARM_PLL_CTRL_ARM_PLL_STABLE_MASK;

    if( ( ulControl & ( ANADIG_PLL_ARM_PLL_CTRL_POWERUP_MASK | ANADIG_PLL_ARM_PLL_CTRL_ENABLE_CLK_MASK ) ) != 0UL )
    {
        ulControl &= ~( ANADIG_PLL_ARM_PLL_CTRL_POWERUP_MASK | ANADIG_PLL_ARM_PLL_CTRL_ENABLE_CLK_MASK );
        ulControl |= ANADIG_PLL_ARM_PLL_CTRL_ARM_PLL_GATE_MASK;
        ANADIG_PLL->ARM_PLL_CTRL = ulControl;
    }

    ulControl &= ~( ANADIG_PLL_ARM_PLL_CTRL_DIV_SELECT_MASK | ANADIG_PLL_ARM_PLL_CTRL_POST_DIV_SEL_MASK );
    ulControl |= ANADIG_PLL_ARM_PLL_CTRL_DIV_SELECT( clockARM_PLL_LOOP_DIV ) | ANADIG_PLL_ARM_PLL_CTRL_POST_DIV_SEL( clockARM_PLL_POST_DIV2 ) |
                 ANADIG_PLL_ARM_PLL_CTRL_ARM_PLL_GATE_MASK | ANADIG_PLL_ARM_PLL_CTRL_POWERUP_MASK | ANADIG_PLL_ARM_PLL_CTRL_HOLD_RING_OFF_MASK;
    ANADIG_PLL->ARM_PLL_CTRL = ulControl;
    __DSB();
    __ISB();
    prvDelayUs( 30U );

    ulControl &= ~ANADIG_PLL_ARM_PLL_CTRL_HOLD_RING_OFF_MASK;
    ANADIG_PLL->ARM_PLL_CTRL = ulControl;

    while( ( ANADIG_PLL->ARM_PLL_CTRL & ANADIG_PLL_ARM_PLL_CTRL_ARM_PLL_STABLE_MASK ) == 0UL )
    {
    }

    ulControl |= ANADIG_PLL_ARM_PLL_CTRL_ENABLE_CLK_MASK;
    ulControl &= ~ANADIG_PLL_ARM_PLL_CTRL_ARM_PLL_GATE_MASK;
    ANADIG_PLL->ARM_PLL_CTRL = ulControl;
}

static void prvM7Root( uint32_t ulMux )
{
    CCM->CLOCK_ROOT[ clockCCM_ROOT_M7 ].CONTROL = CCM_CLOCK_ROOT_CONTROL_MUX( ulMux ) | CCM_CLOCK_ROOT_CONTROL_DIV( 0U );
    __DSB();
    __ISB();
}

void vClockSetM7Run( void )
{
    prvDcdcRun();
    prvBodyBiasM7();
    prvM7Root( clockM7_MUX_OSC_RC_48M_DIV2 ); /* off any PLL while it changes */
    prvPllLdoOn();
    prvArmPll996();
    prvM7Root( clockM7_MUX_ARM_PLL );
}
