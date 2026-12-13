/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * USB Audio Class 1 and 2 host, full speed (TinyUSB has none): the radio's
 * USB codec.
 *
 * A TinyUSB application class driver claims a UAC1 or UAC2 function (AudioControl
 * interface plus its AudioStreaming interfaces) and records, per direction,
 * the alternate setting to use: PCM, 16-bit, mono or stereo (stereo
 * preferred), offering 48 kHz.  When the device is configured it tells the
 * owner (vUsbAudioSetNotify); the owner then calls xUsbAudioStart() from its
 * own task, which selects the alternate settings, sets the sampling rate and
 * starts the isochronous streams (port/ehci_iso.h).
 *
 * Streaming runs in the EHCI interrupt, between the USB packets and two
 * sample rings behind the RadioAudio_t interface.
 */

#ifndef USB_AUDIO_HOST_H
#define USB_AUDIO_HOST_H

#include <stdbool.h>
#include <stdint.h>

#include "radio_audio.h"

#define usbaudioSAMPLE_RATE    48000UL

/* Called in the USB host task: bMounted true when an audio device is ready to
 * start, false when it has gone.  Keep it short (post to a queue). */
typedef void ( * UsbAudioNotify_t )( uint8_t ucDaddr,
                                     bool xMounted );

void vUsbAudioSetNotify( UsbAudioNotify_t pxNotify );

/* The radio task (not the USB host task): bounded control requests
 * (usb_request.h).  xUsbAudioStart() starts streaming only at a verified
 * 48 kHz, and discards its result if the device was removed meanwhile. */
bool xUsbAudioStart( uint8_t ucDaddr );
void vUsbAudioStop( void );

/* The configured audio device's address, 0 when there is none. */
uint8_t ucUsbAudioDevice( void );

RadioAudio_t xUsbAudioGetRadioAudio( void );

/* The radio's audio OUT stream is running, so transmit samples reach it. */
bool xUsbAudioCanTransmit( void );

/* One console line on the running streams: isochronous packets, bytes and
 * errors each way since the start, and the ring overruns and underruns. */
void vUsbAudioLogStats( void );

#endif /* USB_AUDIO_HOST_H */
