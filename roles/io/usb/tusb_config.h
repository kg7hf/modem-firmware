/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * TinyUSB configuration, role half: what the io role uses the stacks for.
 * The chip half (controller, root-hub ports, DMA memory) is the platform's
 * tusb_platform_config.h.
 *
 * Device: one CDC ACM function to the PC.
 * Host: the radio.  The IC-9100 adds its own full-speed hub with two CP2102
 * serial bridges and a PCM2901 audio codec, behind the board's hub.
 */

#ifndef TUSB_CONFIG_H
#define TUSB_CONFIG_H

#include "tusb_platform_config.h"

#define CFG_TUSB_OS                 OPT_OS_FREERTOS

/* TinyUSB's own log goes to this core's console (hal::console).  Level 1
 * prints only TinyUSB's errors.  Level 2 traces host enumeration, which
 * overflows the M4's 16 KB log ring and loses the "radio:"/"audio:" lines:
 * build with -DCFG_TUSB_DEBUG=2 only when debugging USB. */
#ifndef CFG_TUSB_DEBUG
    #define CFG_TUSB_DEBUG          1
#endif
#define CFG_TUSB_DEBUG_PRINTF       tinyusb_log_printf     /* main.cpp */
/* A message prints when CFG_TUSB_DEBUG >= its stack's level: the device
 * stack (working) stays quiet, the host stack traces. */
#define CFG_TUD_LOG_LEVEL           3
#define CFG_TUH_LOG_LEVEL           2

/* A platform without a USB device on this core (the SK-AM64: its PC link
 * is a UART) defines CFG_TUD_ENABLED 0 in tusb_platform_config.h. */
#ifndef CFG_TUD_ENABLED
    #define CFG_TUD_ENABLED         1
#endif
#define CFG_TUD_ENDPOINT0_SIZE      64
/* Events one tud_task_ext() call handles before it returns, so a busy link
 * cannot keep the device service from answering its supervisor
 * (roles/io/usb/usb_pump.hpp). */
#define CFG_TUD_TASK_EVENTS_PER_RUN 16

#define CFG_TUD_CDC                 1
#define CFG_TUD_MSC                 0
#define CFG_TUD_HID                 0
#define CFG_TUD_MIDI                0
#define CFG_TUD_VENDOR              0

#define CFG_TUD_CDC_RX_BUFSIZE      1024
#define CFG_TUD_CDC_TX_BUFSIZE      1024
#define CFG_TUD_CDC_EP_BUFSIZE      512   /* high-speed bulk packet */

#define CFG_TUH_ENABLED             1
/* The same bound for tuh_task_ext() and the host service (audio streams
 * queue an event per transfer). */
#define CFG_TUH_TASK_EVENTS_PER_RUN 16
#define CFG_TUH_HUB                 2     /* the board's hub + the radio's hub */
#define CFG_TUH_DEVICE_MAX          8
/* Holds a device's whole configuration descriptor during enumeration. The
 * IC-9100's PCM2901 (UAC1 with its alternate settings and HID) is 1191
 * bytes, and a descriptor that does not fit stops enumeration of everything
 * after it (usbh.c's process_enumeration assert). */
#define CFG_TUH_ENUMERATION_BUFSIZE 2048
#define CFG_TUH_INTERFACE_MAX       8

#define CFG_TUH_CDC                 2     /* the IC-9100's two serial ports */
#define CFG_TUH_CDC_CP210X          1
#define CFG_TUH_CDC_FTDI            0
#define CFG_TUH_CDC_CH34X           0
#define CFG_TUH_CDC_PL2303          0
#define CFG_TUH_CDC_RX_BUFSIZE      512
#define CFG_TUH_CDC_TX_BUFSIZE      512

#endif /* TUSB_CONFIG_H */
