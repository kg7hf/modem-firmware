/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * TinyUSB host controller port: the STM32MP1's EHCI (USBH, USB-A ports).
 *
 * The EHCI driver itself is ehci_stm32mp1.c, our fixed copy of TinyUSB's
 * src/portable/ehci/ehci.c (see its header).  This file supplies what is
 * chip-specific:
 *   - the register addresses: capability registers at USB1HSFSP1_BASE
 *     (0x5800D000), operational registers CAPLENGTH bytes after them;
 *   - the interrupt (USBH_EHCI_IRQn, 75 on the M4 NVIC);
 *   - CONFIGFLAG.  TinyUSB's EHCI code skips it ("not used by NXP"), but on
 *     a standard EHCI with a companion controller every port belongs to the
 *     companion (the OHCI) until CONFIGFLAG = 1.  Without it the EHCI never
 *     sees the on-board hub.
 *
 * The A7 has already clocked and reset the USB host controller and locked
 * the USB PHY PLL (lUSBPhyPrepareForOTG()).
 */

#include <stdint.h>

#include "tusb_option.h"

#if CFG_TUH_ENABLED

#include "stm32mp1xx.h"
#include "host/hcd.h"
#include "portable/ehci/ehci_api.h"
#include "m4_log.h"

#define ehciCAP_BASE           USB1HSFSP1_BASE
#define ehciCAP_HCSPARAMS      0x04UL
#define ehciCAP_HCCPARAMS      0x08UL
#define ehciHCC_PFL            ( 1UL << 1 )   /* programmable frame list size */
#define ehciOP_CONFIGFLAG      0x40UL         /* offset in the operational registers */

/*-----------------------------------------------------------*/

bool hcd_init( uint8_t rhport,
               const tusb_rhport_init_t * rh_init )
{
    uint32_t ulCapLength = *( volatile uint8_t * ) ehciCAP_BASE;
    uint32_t ulOpBase = ehciCAP_BASE + ulCapLength;
    uint32_t ulHCC = *( volatile uint32_t * ) ( ehciCAP_BASE + ehciCAP_HCCPARAMS );

    ( void ) rh_init;

    vM4LogPrintf( "M4 USBH: EHCI caplength %u, HCSPARAMS 0x%08x, HCCPARAMS 0x%08x (frame list %s)\r\n",
                  ( unsigned ) ulCapLength,
                  ( unsigned ) *( volatile uint32_t * ) ( ehciCAP_BASE + ehciCAP_HCSPARAMS ),
                  ( unsigned ) ulHCC, ( ( ulHCC & ehciHCC_PFL ) != 0UL ) ? "programmable" : "FIXED at 1024" );

    if( ( ulHCC & ehciHCC_PFL ) == 0UL )
    {
        /* TinyUSB's standard-EHCI path allocates a 256-entry frame list. */
        vM4LogPutString( "M4 USBH: frame list size not programmable; EHCI not started\r\n" );
        return false;
    }

    if( !ehci_init( rhport, ehciCAP_BASE, ulOpBase ) )
    {
        return false;
    }

    /* Route all root ports to the EHCI rather than the companion OHCI. */
    *( volatile uint32_t * ) ( ulOpBase + ehciOP_CONFIGFLAG ) = 1UL;
    __DSB();

    return true;
}
/*-----------------------------------------------------------*/

void hcd_int_enable( uint8_t rhport )
{
    ( void ) rhport;
    NVIC_EnableIRQ( USBH_EHCI_IRQn );
}

void hcd_int_disable( uint8_t rhport )
{
    ( void ) rhport;
    NVIC_DisableIRQ( USBH_EHCI_IRQn );
}
/*-----------------------------------------------------------*/

#endif /* CFG_TUH_ENABLED */
