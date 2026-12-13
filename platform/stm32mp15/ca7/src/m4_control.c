/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Cortex-M4 start-up and shared hardware set-up, from A7 core 0.
 *
 * Sources for the sequences:
 *   - M4 hold/boot: Linux drivers/remoteproc/stm32_rproc.c and
 *     stm32mp151.dtsi (st,syscfg-holdboot = RCC_MP_GCR bit 0, 1 = boot).
 *   - ETZPC: TF-A drivers/st/etzpc/etzpc.c (2 bits per peripheral, 16 per
 *     DECPROT word from offset 0x10, lock bits from 0x30; 3 = non-secure
 *     read/write) and the IDs in TF-A plat/st/stm32mp1/stm32mp1_def.h.
 *   - USB PHY: Linux drivers/phy/st/phy-stm32-usbphyc.c (PLL value for a
 *     24 MHz reference: NDIV 60, no fraction), drivers/regulator/stm32-pwr.c
 *     (PWR_CR3 regulators) and stm32mp15xx-dkx.dtsi (PHY port 2 to OTG,
 *     PHY 3.3 V from PMIC LDO4).
 */

#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"

#include "stm32mp1xx.h"
#include "board.h"
#include "clock.h"
#include "console.h"
#include "stpmic1.h"
#include "memory_map.h"
#include "m4_handoff.h"
#include "m4_control.h"

/* ETZPC (not in the CMSIS device header). */
#define etzpcBASE               0x5C007000UL
#define etzpcDECPROT( n )       ( *( volatile uint32_t * ) ( etzpcBASE + 0x010UL + ( ( n ) * 4UL ) ) )
#define etzpcDECPROT_LOCK( n )  ( *( volatile uint32_t * ) ( etzpcBASE + 0x030UL + ( ( n ) * 4UL ) ) )
#define etzpcNS_RW              0x3UL
#define etzpcTZMA1_SIZE         ( *( volatile uint32_t * ) ( etzpcBASE + 0x004UL ) )   /* SYSRAM secure size, 4 KB pages from the base */
#define etzpcTZMA_LOCK          ( 1UL << 31 )
#define etzpcID_SRAM1           80UL
#define etzpcID_SRAM4           83UL
#define etzpcID_RETRAM          84UL
#define etzpcID_OTG             85UL

/* Device unique ID: OTP words 13-15 (BSEC shadow registers). */
#define bsecOTP_DATA( n )       ( *( volatile uint32_t * ) ( BSEC_BASE + 0x200UL + ( ( n ) * 4UL ) ) )
#define bsecUID_FIRST_WORD      13UL

/* USBPHYC PLL for a 24 MHz reference (Linux phy-stm32-usbphyc.c):
 * FVCO 2880 MHz, NDIV = 2880 / (2 x 24) = 60, FRACIN = 0, with dithering
 * and strobe bypass as the driver sets them. */
#define usbphycPLL_24MHZ        ( USBPHYC_PLL_PLLDITHEN1 | USBPHYC_PLL_PLLDITHEN0 | USBPHYC_PLL_PLLSTRBYP | ( 60UL << USBPHYC_PLL_PLLNDIV_Pos ) )

#define rccUSBPHYSRC_HSE        0x0UL                         /* hse_ker_ck, 24 MHz */
#define rccUSBOSRC_PHY          RCC_USBCKSELR_USBOSRC         /* 48 MHz from the USB PHY */

#define stusbI2C_ADDRESS        0x28U                         /* STUSB1600 on I2C4 (DK boards) */

#define m4START_TIMEOUT_US      200000UL
#define pwrREGULATOR_TIMEOUT_US 20000UL

static M4Handoff_t * const pxHandoff = ( M4Handoff_t * ) mmSHARED_A7;

/*-----------------------------------------------------------*/

static int32_t prvWaitSet( volatile uint32_t * pulRegister,
                           uint32_t ulMask,
                           uint32_t ulTimeoutUs )
{
    uint64_t ullDeadline = ullClockNowUs() + ulTimeoutUs;

    while( ( *pulRegister & ulMask ) != ulMask )
    {
        if( ullClockNowUs() > ullDeadline )
        {
            return -1;
        }
    }

    return 0;
}
/*-----------------------------------------------------------*/

/* Open one ETZPC-protected peripheral to non-secure masters (the M4). */
static int32_t prvETZPCOpen( uint32_t ulID )
{
    uint32_t ulWord = ulID / 16UL;
    uint32_t ulShift = ( ulID % 16UL ) * 2UL;

    if( ( etzpcDECPROT_LOCK( ulID / 32UL ) & ( 1UL << ( ulID % 32UL ) ) ) != 0UL )
    {
        return m4ERR_ETZPC_LOCKED;
    }

    etzpcDECPROT( ulWord ) = ( etzpcDECPROT( ulWord ) & ~( 3UL << ulShift ) ) | ( etzpcNS_RW << ulShift );
    return 0;
}
/*-----------------------------------------------------------*/

static int32_t prvETZPCOpenForM4( void )
{
    uint32_t ulID;
    int32_t lResult = 0;

    RCC->MP_APB5ENSETR = RCC_MP_APB5ENSETR_TZPCEN;
    __DSB();

    for( ulID = etzpcID_SRAM1; ulID <= etzpcID_OTG; ulID++ )
    {
        if( prvETZPCOpen( ulID ) != 0 )
        {
            vConsolePrintf( "  ETZPC   peripheral %u is locked\r\n", ( unsigned ) ulID );
            lResult = m4ERR_ETZPC_LOCKED;
        }
    }

    /* SYSRAM: keep the A7's part secure, make the top block (the M4's USB
     * host DMA area) non-secure, so the M4 and the EHCI can use it. */
    {
        uint32_t ulBefore = etzpcTZMA1_SIZE;
        uint32_t ulSecurePages = ( mmUSB_DMA_BASE - mmSYSRAM_BASE ) / 4096UL;

        if( ( ulBefore & etzpcTZMA_LOCK ) != 0UL )
        {
            vConsolePrintf( "  ETZPC   TZMA1 (SYSRAM) is locked at 0x%08x\r\n", ( unsigned ) ulBefore );
            lResult = m4ERR_ETZPC_LOCKED;
        }
        else
        {
            etzpcTZMA1_SIZE = ulSecurePages;
            vConsolePrintf( "  ETZPC   SYSRAM secure size 0x%03x -> 0x%03x pages (top %u KB non-secure for USB DMA)\r\n",
                            ( unsigned ) ulBefore, ( unsigned ) etzpcTZMA1_SIZE, ( unsigned ) ( mmUSB_DMA_SIZE / 1024UL ) );
        }
    }

    __DSB();
    return lResult;
}
/*-----------------------------------------------------------*/

/* What the STUSB1600 Type-C controller on CN7 reports (read only). */
static void prvReportTypeC( void )
{
    uint8_t ucValue;
    uint8_t ucReg;

    vConsolePrintf( "  CN7     STUSB1600 regs 0x0B-0x12:" );

    for( ucReg = 0x0BU; ucReg <= 0x12U; ucReg++ )
    {
        if( lI2C4ReadRegister( stusbI2C_ADDRESS, ucReg, &ucValue ) == 0 )
        {
            vConsolePrintf( " %02x", ( unsigned ) ucValue );
        }
        else
        {
            vConsolePrintf( " --" );
        }
    }

    vConsolePrintf( "\r\n" );
}
/*-----------------------------------------------------------*/

void vM4StopAndQuiesceUSB( void )
{
    volatile uint32_t ulDelay;

    /* Hold and reset the M4 so an image left running by an earlier boot
     * (a debugger reload) stops using the MCU buses.  Stop the M4's watchdog
     * too (WWDG1 counts on the APB1 clock): a held M4 cannot feed it. */
    RCC->MP_GCR &= ~RCC_MP_GCR_BOOT_MCU;
    RCC->MP_GRSTCSETR = RCC_MP_GRSTCSETR_MCURST;
    RCC->MC_APB1ENCLRR = RCC_MC_APB1ENSETR_WWDG1EN;

    /* Reset both USB controllers: the EHCI keeps running its DMA schedule
     * after the M4 stops, and must not be mid-transfer while the clock tree
     * is reprogrammed. */
    RCC->AHB6RSTSETR = RCC_AHB6RSTSETR_USBHRST;
    RCC->AHB2RSTSETR = RCC_AHB2RSTSETR_USBORST;

    for( ulDelay = 0; ulDelay < 1000UL; ulDelay++ )
    {
    }

    RCC->AHB6RSTCLRR = RCC_AHB6RSTCLRR_USBHRST;
    RCC->AHB2RSTCLRR = RCC_AHB2RSTCLRR_USBORST;
    __DSB();
}
/*-----------------------------------------------------------*/

int32_t lUSBPhyPrepareForOTG( void )
{
    uint8_t ucLDO4;

    /* 3.3 V for the PHY: PMIC LDO4 (vdd_usb). */
    if( lPMICEnableUSBSupply( &ucLDO4 ) != 0 )
    {
        vConsolePrintf( "  USB     PMIC LDO4 (USB 3.3 V) could not be enabled (was 0x%02x)\r\n", ( unsigned ) ucLDO4 );
        return m4ERR_USB_SUPPLY;
    }

    vConsolePrintf( "  USB     PMIC LDO4 was 0x%02x, now on\r\n", ( unsigned ) ucLDO4 );

    /* The PHY's 1.1 V and 1.8 V supplies and the 3.3 V USB detector. */
    PWR->CR3 |= PWR_CR3_REG11EN;

    if( prvWaitSet( &PWR->CR3, PWR_CR3_REG11RDY, pwrREGULATOR_TIMEOUT_US ) != 0 )
    {
        vConsolePrintf( "  USB     PWR 1.1 V regulator not ready\r\n" );
        return m4ERR_USB_REGULATOR;
    }

    PWR->CR3 |= PWR_CR3_REG18EN;

    if( prvWaitSet( &PWR->CR3, PWR_CR3_REG18RDY, pwrREGULATOR_TIMEOUT_US ) != 0 )
    {
        vConsolePrintf( "  USB     PWR 1.8 V regulator not ready\r\n" );
        return m4ERR_USB_REGULATOR;
    }

    PWR->CR3 |= PWR_CR3_USB33DEN;

    if( prvWaitSet( &PWR->CR3, PWR_CR3_USB33RDY, pwrREGULATOR_TIMEOUT_US ) != 0 )
    {
        vConsolePrintf( "  USB     USB 3.3 V not detected (USB33RDY)\r\n" );
        return m4ERR_USB_REGULATOR;
    }

    /* Clocks: the PHY from the HSE, the OTG's 48 MHz from the PHY. */
    RCC->USBCKSELR = ( RCC->USBCKSELR & ~( RCC_USBCKSELR_USBPHYSRC | RCC_USBCKSELR_USBOSRC ) ) |
                     rccUSBPHYSRC_HSE | rccUSBOSRC_PHY;
    RCC->MP_APB4ENSETR = RCC_MP_APB4ENSETR_USBPHYEN;
    RCC->MP_AHB2ENSETR = RCC_MP_AHB2ENSETR_USBOEN;
    RCC->MC_AHB2ENSETR = RCC_MC_AHB2ENSETR_USBOEN;     /* stays clocked for the M4 */
    RCC->MP_AHB6ENSETR = RCC_MP_AHB6ENSETR_USBHEN;     /* USB host (EHCI/OHCI), USB-A ports */
    RCC->MC_AHB6ENSETR = RCC_MC_AHB6ENSETR_USBHEN;
    __DSB();

    RCC->APB4RSTSETR = RCC_APB4RSTSETR_USBPHYRST;
    vClockDelayUs( 2UL );
    RCC->APB4RSTCLRR = RCC_APB4RSTCLRR_USBPHYRST;
    RCC->AHB2RSTSETR = RCC_AHB2RSTSETR_USBORST;
    RCC->AHB6RSTSETR = RCC_AHB6RSTSETR_USBHRST;
    vClockDelayUs( 2UL );
    RCC->AHB2RSTCLRR = RCC_AHB2RSTCLRR_USBORST;
    RCC->AHB6RSTCLRR = RCC_AHB6RSTCLRR_USBHRST;
    vClockDelayUs( 100UL );

    /* PHY PLL: program with the PLL off, enable, let it lock. */
    USBPHYC->PLL = usbphycPLL_24MHZ;
    USBPHYC->PLL = usbphycPLL_24MHZ | USBPHYC_PLL_PLLEN;
    vClockDelayUs( 1000UL );

    /* PHY port 2 to the OTG controller (SWITHOST = 0), as the DK DT sets. */
    USBPHYC->MISC &= ~USBPHYC_MISC_SWITHOST;
    __DSB();

    vConsolePrintf( "  USB     PHY PLL 0x%08x, MISC 0x%08x, PWR_CR3 0x%08x, USBCKSELR 0x%08x\r\n",
                    ( unsigned ) USBPHYC->PLL, ( unsigned ) USBPHYC->MISC,
                    ( unsigned ) PWR->CR3, ( unsigned ) RCC->USBCKSELR );
    prvReportTypeC();

    return 0;
}
/*-----------------------------------------------------------*/

/* Copy one part of the M4 image, then check it. */
static int32_t prvCopyPart( volatile uint8_t * pucTo,
                            const uint8_t * pucFrom,
                            uint32_t ulLength,
                            const char * pcWhere )
{
    uint32_t i;

    for( i = 0; i < ulLength; i++ )
    {
        pucTo[ i ] = pucFrom[ i ];
    }

    __DSB();

    for( i = 0; i < ulLength; i++ )
    {
        if( pucTo[ i ] != pucFrom[ i ] )
        {
            vConsolePrintf( "  M4      %s copy differs at offset %u\r\n", pcWhere, ( unsigned ) i );
            return m4ERR_COPY;
        }
    }

    return 0;
}
/*-----------------------------------------------------------*/

int32_t lM4Start( const uint8_t * pucImage,
                  uint32_t ulLength,
                  const uint8_t * pucSram2Image,
                  uint32_t ulSram2Length,
                  uint32_t ulUSBPhyReady )
{
    volatile uint8_t * pucRetram = ( volatile uint8_t * ) mmRETRAM_A7;
    volatile uint8_t * pucSram2 = ( volatile uint8_t * ) mmM4_TO_A7( mmSRAM2_M4 );
    uint64_t ullDeadline;
    uint32_t i;
    int32_t lResult;

    if( ( ulLength > mmRETRAM_SIZE ) || ( ulSram2Length > mmSRAM2_SIZE ) )
    {
        return m4ERR_COPY;
    }

    /* Hold the M4 (BOOT_MCU = 0) and reset it, so it stops if an earlier
     * image left it running (a debugger reload of the A7).  Its watchdog is
     * stopped while it is held, and clocked again before it is released. */
    RCC->MP_GCR &= ~RCC_MP_GCR_BOOT_MCU;
    RCC->MP_GRSTCSETR = RCC_MP_GRSTCSETR_MCURST;
    RCC->MC_APB1ENCLRR = RCC_MC_APB1ENSETR_WWDG1EN;
    vClockDelayUs( 1000UL );

    lResult = prvETZPCOpenForM4();

    RCC->MP_MLAHBENSETR = RCC_MP_MLAHBENSETR_RETRAMEN;
    RCC->MC_MLAHBENSETR = RCC_MC_MLAHBENSETR_RETRAMEN;

    /* The M4's clock is the system counter's read-only view (STGENR).  Its
     * bus clock is off after reset, and then every read returns 0: time
     * stands still on the M4. */
    RCC->MC_APB4ENSETR = RCC_MC_APB4ENSETR_STGENROEN;

    /* RNG2, for the M4's boot identity (hal::system::boot_id()): its kernel
     * clock from PLL4 R (RNG2SRC = 1), which stage 1 has running. */
    RCC->RNG2CKSELR = 1UL << RCC_RNG2CKSELR_RNG2SRC_Pos;
    RCC->MC_AHB3ENSETR = RCC_MC_AHB3ENSETR_RNG2EN;

    /* SDMMC1 (the microSD card) and its pins (GPIOC, GPIOD), for the M4's
     * settings storage: the card is the M4's once it runs.  Kernel clock
     * from the HSI, as stage 1 uses it. */
    RCC->SDMMC12CKSELR = ( RCC->SDMMC12CKSELR & ~RCC_SDMMC12CKSELR_SDMMC12SRC ) | ( 3UL << RCC_SDMMC12CKSELR_SDMMC12SRC_Pos );
    RCC->MC_AHB6ENSETR = RCC_MC_AHB6ENSETR_SDMMC1EN;
    RCC->MC_AHB4ENSETR = RCC_MC_AHB4ENSETR_GPIOCEN | RCC_MC_AHB4ENSETR_GPIODEN;
    __DSB();

    /* The image: its time-critical part into RETRAM (the M4's address 0),
     * the rest into SRAM2 (platform/stm32mp15/cm4/STM32MP157DXX_CM4.ld). */
    if( ( prvCopyPart( pucRetram, pucImage, ulLength, "RETRAM" ) != 0 ) ||
        ( prvCopyPart( pucSram2, pucSram2Image, ulSram2Length, "SRAM2" ) != 0 ) )
    {
        return m4ERR_COPY;
    }

    /* Hand-off block. */
    for( i = 0; i < sizeof( M4Handoff_t ) / 4U; i++ )
    {
        ( ( volatile uint32_t * ) pxHandoff )[ i ] = 0UL;
    }

    pxHandoff->version = m4hoVERSION;
    pxHandoff->mcu_hz = ulClockGetMCUHz();
    pxHandoff->stgen_hz = __get_CNTFRQ();
    pxHandoff->chip_uid[ 0 ] = bsecOTP_DATA( bsecUID_FIRST_WORD );
    pxHandoff->chip_uid[ 1 ] = bsecOTP_DATA( bsecUID_FIRST_WORD + 1UL );
    pxHandoff->chip_uid[ 2 ] = bsecOTP_DATA( bsecUID_FIRST_WORD + 2UL );
    pxHandoff->usb_phy_ready = ulUSBPhyReady;
    __DSB();
    pxHandoff->magic = m4hoMAGIC;
    __DSB();

    /* Let the M4 run: no standby on deep sleep, its watchdog clocked (the M4
     * starts and feeds it), then release the hold. */
    PWR->MCUCR &= ~PWR_MCUCR_PDDS;
    RCC->MC_APB1ENSETR = RCC_MC_APB1ENSETR_WWDG1EN;
    RCC->MP_GCR |= RCC_MP_GCR_BOOT_MCU;
    __DSB();

    ullDeadline = ullClockNowUs() + m4START_TIMEOUT_US;

    while( pxHandoff->m4_state == m4hoSTATE_RESET )
    {
        if( ullClockNowUs() > ullDeadline )
        {
            return m4ERR_NO_START;
        }

        /* Called from a task (main.c): sleep between checks rather than
         * spin.  Before the scheduler (a debugger session) it still spins. */
        if( xTaskGetSchedulerState() == taskSCHEDULER_RUNNING )
        {
            vTaskDelay( 1 );
        }
    }

    /* Leaving RESET is not success by itself: a fault during the M4's start
     * leaves it there too. */
    if( pxHandoff->m4_state == m4hoSTATE_FAULT )
    {
        vConsolePrintf( "  M4      FAULT during start: PC/IPSR 0x%08x CFSR 0x%08x\r\n",
                        ( unsigned ) pxHandoff->m4_fault_pc, ( unsigned ) pxHandoff->m4_fault_cfsr );
        return m4ERR_FAULT;
    }

    return lResult;
}
/*-----------------------------------------------------------*/

void vM4LogPump( void )
{
    static uint32_t ulReportedState = m4hoSTATE_RESET;
    static int xAtLineStart = 1;
    uint32_t ulHead;
    uint32_t ulTail;
    uint32_t ulTaken = 0UL;

    if( pxHandoff->magic != m4hoMAGIC )
    {
        return;
    }

    ulHead = pxHandoff->log_head;
    __DMB();
    ulTail = pxHandoff->log_tail;

    /* One console record per M4 line: the lock is held from "[M4] " to the
     * line's '\n', so A7 output cannot land inside it.  The M4 writes whole
     * lines into the ring; a line still incomplete at its end (TinyUSB's
     * trace is printed in fragments) is released and continued next time. */
    while( ulTail != ulHead )
    {
        char cChar = pxHandoff->log[ ulTail & ( m4hoLOG_SIZE - 1UL ) ];

        if( xAtLineStart != 0 )
        {
            ulTaken = ulConsoleLock();
            vConsolePutString( "[M4] " );
        }

        vConsolePutChar( cChar );
        xAtLineStart = ( cChar == '\n' ) ? 1 : 0;
        ulTail++;

        if( xAtLineStart != 0 )
        {
            vConsoleUnlock( ulTaken );
            ulTaken = 0UL;
        }
    }

    vConsoleUnlock( ulTaken );   /* a line not finished yet */

    __DMB();
    pxHandoff->log_tail = ulTail;

    if( ( pxHandoff->m4_state == m4hoSTATE_FAULT ) && ( ulReportedState != m4hoSTATE_FAULT ) )
    {
        vConsolePrintf( "\r\n[M4] *** fault: PC/IPSR 0x%08x CFSR 0x%08x ***\r\n",
                        ( unsigned ) pxHandoff->m4_fault_pc, ( unsigned ) pxHandoff->m4_fault_cfsr );
    }

    ulReportedState = pxHandoff->m4_state;
}
/*-----------------------------------------------------------*/
