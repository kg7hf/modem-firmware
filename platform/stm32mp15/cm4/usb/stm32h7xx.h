/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * STM32MP1 stand-in for "stm32h7xx.h", included only by TinyUSB's DWC2 port
 * (src/portable/synopsys/dwc2/dwc2_stm32.h) when CFG_TUSB_MCU is
 * OPT_MCU_STM32H7.  See tusb_config.h for why.
 *
 * It provides the CMSIS device header (Cortex-M4 view of the MP1) and names
 * the MP1's one OTG controller as TinyUSB's high-speed port:
 *   USB_OTG_HS_PERIPH_BASE, OTG_HS_IRQn.
 *
 * TinyUSB's full-speed entry stays out: its H7 code defines
 * USB_OTG_FS_PERIPH_BASE only when USB2_OTG_FS is undefined, and ST's MP1
 * header defines USB2_OTG_FS (as a null pointer: there is no FS instance).
 * The controller table then holds just the OTG, as rhport 0.  (Defining the
 * H7 single-port name USB1_OTG_HS_PERIPH_BASE instead left the table empty
 * for that reason, and TinyUSB read a garbage base address.)
 */

#ifndef TUSB_MP1_AS_H7_H
#define TUSB_MP1_AS_H7_H

#include "stm32mp1xx.h"

#define USB_OTG_HS_PERIPH_BASE    USBOTG_BASE    /* 0x49000000 */
#define OTG_HS_IRQn               OTG_IRQn       /* 98 on the M4 NVIC */

#endif /* TUSB_MP1_AS_H7_H */
