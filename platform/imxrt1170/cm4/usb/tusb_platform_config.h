/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * TinyUSB configuration, chip half: the i.MX RT1176 M4's USB controllers.
 * The role's tusb_config.h includes this and adds what it uses the stacks
 * for (classes, buffer sizes, log levels).
 *
 * Device: USB_OTG1 (the EVK's J20), TinyUSB's ChipIdea device driver.
 * Host: USB_OTG2 (the connector labelled 18, through an OTG adapter), the
 * ChipIdea host port with our fixed EHCI driver
 * (services/radio_host/usb/ehci_fixed.c, which keeps NXP's paths).
 */

#ifndef TUSB_PLATFORM_CONFIG_H
#define TUSB_PLATFORM_CONFIG_H

#define CFG_TUSB_MCU                OPT_MCU_MIMXRT1XXX

#define BOARD_TUD_RHPORT            0
#define CFG_TUD_MAX_SPEED           OPT_MODE_HIGH_SPEED

#define BOARD_TUH_RHPORT            1
#define CFG_TUH_MAX_SPEED           OPT_MODE_HIGH_SPEED

/* The controllers cannot reach the M4's TCM: everything they reach by DMA
 * (the device's queue heads and endpoint buffers, the EHCI schedule and the
 * host's transfer buffers) goes in ".usb_dma", in OCRAM1
 * (cm4/MIMXRT1176_cm4_tcm.ld). The M4 runs with its caches off. */
#define CFG_TUSB_MEM_SECTION        __attribute__( ( section( ".usb_dma" ) ) )
#define CFG_TUSB_MEM_ALIGN          __attribute__( ( aligned( 32 ) ) )
#define CFG_TUH_MEM_SECTION         __attribute__( ( section( ".usb_dma" ) ) )
#define CFG_TUH_MEM_ALIGN           __attribute__( ( aligned( 32 ) ) )

#endif /* TUSB_PLATFORM_CONFIG_H */
