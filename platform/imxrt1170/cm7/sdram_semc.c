/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The MIMXRT1170-EVK's SDRAM on the SEMC, for the M7: 64 MB at 0x80000000,
 * a 32-bit SDRAM (9 column and 13 row address bits, 4 banks), CAS latency 3,
 * burst 8.  Run from SystemInit(), before .data and .bss are set up, so it
 * touches no globals until the end, where it zeroes .bss.ext_ram (the linker
 * script places it in SDRAM).
 *
 * The values are NXP's for this board (the EVK's DCD in the MCUXpresso SDK,
 * which the boot ROM runs on an SDK image), written here as register writes:
 * the SEMC clock root, the 58 SEMC pins, the SEMC and SDRAM timing, then the
 * SDRAM start-up commands (precharge all, two auto-refreshes, the mode
 * register).  Where the DCD pads each command with NOPs, this waits for the
 * SEMC to report the command done.  Another SDRAM part needs its own values.
 *
 * NOT TESTED ON HARDWARE YET.  The clock root takes SYS_PLL3_PFD0 (/4,
 * about 166 MHz), as the SDK's DCD does: it assumes the boot ROM leaves that
 * PLL output running, as it does when it runs a DCD.
 */

#include <stdbool.h>
#include <stdint.h>

#include "chip.h"

void vMpuSdramReady( void );   /* mpu_cm7.c */

#define sdramCLOCK_ROOT_SEMC        4U
#define sdramCLOCK_ROOT_CONTROL     0x00000703UL    /* MUX 7 (SYS_PLL3_PFD0), DIV /4 */

/* Pads GPIO_EMC_B1_00..39 and GPIO_EMC_B2_00..17: ALT0 (SEMC), pad control
 * 0x08 (the SDK's).  EMC_B1_39 is the DQS loopback, with SION set. */
#define sdramPAD_B1_FIRST           kIOMUXC_SW_MUX_CTL_PAD_GPIO_EMC_B1_00
#define sdramPAD_B1_LAST            kIOMUXC_SW_MUX_CTL_PAD_GPIO_EMC_B1_39
#define sdramPAD_B2_FIRST           kIOMUXC_SW_MUX_CTL_PAD_GPIO_EMC_B2_00
#define sdramPAD_B2_COUNT           18U
#define sdramMUX_SEMC               0x00U
#define sdramMUX_SEMC_SION          0x10U
#define sdramPAD_CONTROL            0x08U

#define sdramBASE                   0x80000000UL
#define sdramMCR                    0x10000004UL    /* DQS from the pad loopback, bus timeout */
#define sdramBMCR                   0x00000081UL
#define sdramBR0                    0x8000001DUL    /* 0x80000000, 64 MB, SDRAM CS0, valid */
#define sdramSDRAMCR0               0x00000F32UL    /* 32-bit, burst 8, 9 column bits, CL 3 */
#define sdramSDRAMCR1               0x00772A22UL
#define sdramSDRAMCR2               0x00010A0DUL
#define sdramSDRAMCR3_SETUP         0x21210408UL    /* refresh off while starting */
#define sdramSDRAMCR3_RUN           0x21210409UL    /* refresh on */
#define sdramIPCR1_FOUR_BYTES       0x02UL
#define sdramMODE_REGISTER          0x33UL          /* CL 3, burst 8 */

#define sdramIPCMD_KEY              0xA55A0000UL
#define sdramIPCMD_PRECHARGE_ALL    0x0FUL
#define sdramIPCMD_AUTO_REFRESH     0x0CUL
#define sdramIPCMD_MODE_SET         0x0AUL

#define sdramCOMMAND_POLLS          100000UL

static bool prvCommand( uint32_t ulCommand )
{
    SEMC->INTR = SEMC_INTR_IPCMDDONE_MASK | SEMC_INTR_IPCMDERR_MASK;   /* write 1 to clear */
    SEMC->IPCMD = sdramIPCMD_KEY | ulCommand;

    for( uint32_t ulPoll = 0U; ulPoll < sdramCOMMAND_POLLS; ulPoll++ )
    {
        const uint32_t ulStatus = SEMC->INTR;

        if( ( ulStatus & SEMC_INTR_IPCMDDONE_MASK ) != 0U )
        {
            return ( ulStatus & SEMC_INTR_IPCMDERR_MASK ) == 0U;
        }
    }

    return false;
}

/* Returns whether the SDRAM came up.  On failure .bss.ext_ram is not zeroed
 * and must not be used. */
bool xSdramInit( void )
{
    extern uint32_t _sext_ram_bss;
    extern uint32_t _eext_ram_bss;

    CCM->CLOCK_ROOT[ sdramCLOCK_ROOT_SEMC ].CONTROL = sdramCLOCK_ROOT_CONTROL;

    for( uint32_t ulPad = sdramPAD_B1_FIRST; ulPad <= sdramPAD_B1_LAST; ulPad++ )
    {
        IOMUXC->SW_MUX_CTL_PAD[ ulPad ] = ( ulPad == sdramPAD_B1_LAST ) ? sdramMUX_SEMC_SION : sdramMUX_SEMC;
        IOMUXC->SW_PAD_CTL_PAD[ ulPad ] = sdramPAD_CONTROL;
    }

    for( uint32_t ulPad = sdramPAD_B2_FIRST; ulPad < sdramPAD_B2_FIRST + sdramPAD_B2_COUNT; ulPad++ )
    {
        IOMUXC->SW_MUX_CTL_PAD[ ulPad ] = sdramMUX_SEMC;
        IOMUXC->SW_PAD_CTL_PAD[ ulPad ] = sdramPAD_CONTROL;
    }

    SEMC->MCR = sdramMCR;
    SEMC->BMCR0 = sdramBMCR;
    SEMC->BMCR1 = sdramBMCR;
    SEMC->BR[ 0 ] = sdramBR0;
    SEMC->SDRAMCR0 = sdramSDRAMCR0;
    SEMC->SDRAMCR1 = sdramSDRAMCR1;
    SEMC->SDRAMCR2 = sdramSDRAMCR2;
    SEMC->SDRAMCR3 = sdramSDRAMCR3_SETUP;

    SEMC->IPCR0 = sdramBASE;
    SEMC->IPCR1 = sdramIPCR1_FOUR_BYTES;
    SEMC->IPCR2 = 0U;

    if( !prvCommand( sdramIPCMD_PRECHARGE_ALL ) ||
        !prvCommand( sdramIPCMD_AUTO_REFRESH ) ||
        !prvCommand( sdramIPCMD_AUTO_REFRESH ) )
    {
        return false;
    }

    SEMC->IPTXDAT = sdramMODE_REGISTER;

    if( !prvCommand( sdramIPCMD_MODE_SET ) )
    {
        return false;
    }

    SEMC->SDRAMCR3 = sdramSDRAMCR3_RUN;
    __DSB();
    vMpuSdramReady();   /* the MPU kept it closed until now */

    for( uint32_t * pulWord = &_sext_ram_bss; pulWord < &_eext_ram_bss; pulWord++ )
    {
        *pulWord = 0UL;
    }

    return true;
}
