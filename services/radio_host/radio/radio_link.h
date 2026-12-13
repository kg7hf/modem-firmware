/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The radio service's work (radio_link.c), called only from the radio
 * service's task (radio_service.cpp): binding the radio's USB serial ports,
 * its CI-V control and start-up unkey, its audio start, and the software TX
 * limit.  Each call is bounded: every USB request and CI-V exchange in it
 * has a deadline (usb_request.h, radio-control-full's IcomCiv).
 */

#ifndef RADIO_LINK_H
#define RADIO_LINK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Once, before the USB host starts. */
void vRadioLinkInit( void );

/* A serial port (TinyUSB CDC index) mounted or unmounted: identify the
 * radio and its port's role, configure it, and unkey on the CI-V port. */
void vRadioLinkSerialMounted( uint8_t ucIndex );
void vRadioLinkSerialUnmounted( uint8_t ucIndex );

/* A USB audio device (device address) configured: start the streams. */
void vRadioLinkAudioMounted( uint8_t ucDaddr );
void vRadioLinkAudioUnmounted( void );

/* After a lost event: make the ports and the audio match TinyUSB's devices. */
void vRadioLinkReconcile( void );

/* Periodic: the next start-up unkey attempt when one is due, and the
 * software TX limit. */
void vRadioLinkPoll( void );

#ifdef __cplusplus
}
#endif

#endif /* RADIO_LINK_H */
