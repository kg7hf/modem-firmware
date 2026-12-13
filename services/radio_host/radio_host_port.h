/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * What a platform provides to RadioHost.
 *
 * RadioHost (the radio abstraction, the IC-9100 CI-V driver, the radio task,
 * the UAC1 host class and the fixed TinyUSB EHCI driver with isochronous
 * streams) has no chip headers.  It builds on any platform that has:
 *
 *   - FreeRTOS (FreeRTOSConfig.h on the include path);
 *   - TinyUSB 0.21 host with an EHCI root port (tusb_config.h on the include
 *     path, TUP_USBIP_EHCI set by TinyUSB or by tusb_config.h), and the
 *     chip's EHCI port (hcd_init, hcd_int_enable/disable) that calls
 *     ehci_init() and routes the EHCI interrupt to tusb_int_handler();
 *   - CFG_TUH_MEM_SECTION placing EHCI-reachable memory, and, on a part with
 *     a data cache, either that section non-cacheable or
 *     CFG_TUH_MEM_DCACHE_ENABLE with hcd_dcache_* implemented;
 *   - the log function below.
 *
 * Images today: the io role on the STM32MP157 M4 (roles/io/io.cpp
 * provides the log function).
 */

#ifndef RADIO_HOST_PORT_H
#define RADIO_HOST_PORT_H

#ifdef __cplusplus
extern "C" {
#endif

/* One line of log text, printf-style.  Callable from tasks (not from
 * interrupts).  Lines end in "\r\n". */
void vRadioHostLog( const char * pcFormat,
                    ... ) __attribute__( ( format( printf, 1, 2 ) ) );

#ifdef __cplusplus
}
#endif

#endif /* RADIO_HOST_PORT_H */
