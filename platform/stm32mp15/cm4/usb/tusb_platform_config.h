/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * TinyUSB configuration, chip half: the STM32MP15 M4's USB controllers.
 * The role's tusb_config.h includes this and adds what it uses the stacks
 * for (classes, buffer sizes, log levels).
 *
 * Device: the OTG controller (CN7, USB-C).  TinyUSB 0.21.0 has no STM32MP1
 * target.  The MP1's OTG is the same Synopsys DWC2 core as the STM32H7's
 * single-port parts (4 KB FIFO, 9 endpoints), so the build selects
 * OPT_MCU_STM32H7 and stm32h7xx.h (next to this file) maps the H7 names
 * onto the MP1 (base address, interrupt).  TinyUSB reads the PHY type from
 * the core itself and finds the UTMI interface to the USBPHYC, which the A7
 * has already powered and locked.
 *
 * Host: the EHCI (USBH) on the USB-A ports, behind the on-board USB2514 hub.
 */

#ifndef TUSB_PLATFORM_CONFIG_H
#define TUSB_PLATFORM_CONFIG_H

#define CFG_TUSB_MCU                OPT_MCU_STM32H7

#define BOARD_TUD_RHPORT            0
#define CFG_TUD_MAX_SPEED           OPT_MODE_HIGH_SPEED

/* No VBUS sensing: the DK1's CN7 VBUS is not wired to the OTG sense input;
 * TinyUSB then forces the B-session valid. */
#define CFG_TUD_VBUS_DETECT_HW      0

/* CPU FIFO access (no controller DMA): no cache or alignment concerns. */
#define CFG_TUD_DWC2_SLAVE_ENABLE   1
#define CFG_TUD_DWC2_DMA_ENABLE     0

#define CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_ALIGN          __attribute__( ( aligned( 4 ) ) )

#define BOARD_TUH_RHPORT            1
#define CFG_TUH_MAX_SPEED           OPT_MODE_HIGH_SPEED

/* TinyUSB enables its EHCI driver per MCU family; the H7 family we borrow
 * for the DWC2 does not, so name the IP here.  The driver is our fixed copy
 * (services/radio_host/usb/ehci_fixed.c: TinyUSB 0.21.0's ehci.c assumes
 * NXP's EHCI, an 8-entry frame list and NXP-only speed bits); the chip port
 * is hcd_stm32mp1_ehci.c, next to this file.  The 256-entry frame list it
 * uses needs a programmable frame-list size (HCCPARAMS bit 1), which the
 * port checks. */
#define TUP_USBIP_EHCI

/* Everything the EHCI reaches by DMA (its schedule and the transfer
 * buffers) goes in ".usb_dma", the top 32 KB of SYSRAM: the EHCI cannot
 * reach MCU SRAM (platform/stm32mp15/include/memory_map.h).  The M4 has no
 * data cache, so no cache maintenance is needed. */
#define CFG_TUH_MEM_SECTION         __attribute__( ( section( ".usb_dma" ) ) )
#define CFG_TUH_MEM_ALIGN           __attribute__( ( aligned( 4 ) ) )

#endif /* TUSB_PLATFORM_CONFIG_H */
