/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * TinyUSB configuration, chip half: the SK-AM64's M4F.  The role's
 * tusb_config.h includes this and adds what it uses the stacks for.
 *
 * Host only: USB0, an xHCI, with the platform's driver (hcd_xhci.cpp, on
 * xhci.cpp).  No USB device: the SK's PC link is MCU_UART0
 * (pc_link_uart.cpp).
 *
 * Everything the controller reaches by DMA goes in ".usb_dma", MSRAM
 * 0x70172000 - 0x7017FFFF beside the xHCI's own structures
 * (am64x_m4f.ld).  The M4F has no cache.
 */

#ifndef TUSB_PLATFORM_CONFIG_H
#define TUSB_PLATFORM_CONFIG_H

#define CFG_TUSB_MCU                OPT_MCU_NONE
#define CFG_TUD_ENABLED             0
#define BOARD_TUH_RHPORT            0
#define CFG_TUH_MAX_SPEED           OPT_MODE_HIGH_SPEED

#define CFG_TUSB_MEM_SECTION        __attribute__( ( section( ".usb_dma" ) ) )
#define CFG_TUSB_MEM_ALIGN          __attribute__( ( aligned( 64 ) ) )
#define CFG_TUH_MEM_SECTION         __attribute__( ( section( ".usb_dma" ) ) )
#define CFG_TUH_MEM_ALIGN           __attribute__( ( aligned( 64 ) ) )

#endif /* TUSB_PLATFORM_CONFIG_H */
