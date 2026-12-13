/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The radio: its control link, its control (radio_civ.h, radio_civ.hpp) and
 * its audio.
 *
 * The IC-9100 appears on the USB host as a full-speed hub (TUSB2046) with
 * two CP2102 serial bridges and a PCM2901 audio codec.  The CP2102s are told
 * apart by their serial strings, "IC-9100 <serial> A" and "... B" (the
 * radio's USB setting names them): A is CI-V (control, PTT, tuner, data
 * mode), B is the radio's second port.  Both are 10C4:EA60.
 *
 * On every connection of the CI-V port the radio service configures it
 * (19200 8N1, DTR and RTS deasserted: on this radio either can be set to key
 * the transmitter or send CW) and then FORCE-UNKEYS the radio,
 * unconditionally, as the ALE station requirements ask: at boot, and again
 * whenever the radio re-enumerates.  It also enforces the software TX limit.
 *
 * The service is an os-frameworks task (radio_service.hpp); the work it does
 * is in radio_link.c (radio_link.h).
 */

#ifndef RADIO_H
#define RADIO_H

#include <stdbool.h>
#include <stdint.h>

#include "radio_control.h"
#include "radio_audio.h"

#ifdef __cplusplus
extern "C" {
#endif

/* USB host CDC (serial bridge) callbacks, called from usb_host_events.c in
 * the USB host task.  They never block. */
void vRadioSerialMounted( uint8_t ucIndex );
void vRadioSerialUnmounted( uint8_t ucIndex );

/* The radio's second serial port (CP2102 "B"); not open when absent. */
const RadioLink_t * pxRadioGetAuxLink( void );

/* The radio's audio (USB audio today).  The service starts the streams when
 * the radio's codec enumerates. */
RadioAudio_t xRadioGetAudio( void );

#ifdef __cplusplus
}
#endif

#endif /* RADIO_H */
