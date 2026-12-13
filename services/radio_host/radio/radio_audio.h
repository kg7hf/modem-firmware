/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Radio audio: the receive and transmit sample paths, independent of how the
 * radio's audio is attached (part of the radio abstraction, radio_control.h).
 *
 * Implementations:
 *   USB audio (usb_audio_host.c)  a UAC1 codec in the radio (the IC-9100's
 *                                 PCM2901), isochronous over the EHCI.
 *   AUX (to come)                 the DK1's CS42L51 codec on SAI2, for a
 *                                 radio's analogue data/accessory jack.
 *
 * Samples are mono, signed 16-bit, at pxGetSampleRate().  Receive takes the
 * left channel of a stereo source (the IC-9100 main receiver); transmit
 * drives both channels.  Both directions are rings: receive overruns drop the
 * oldest samples' newcomers (counted), transmit underruns send silence.
 */

#ifndef RADIO_AUDIO_H
#define RADIO_AUDIO_H

#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    uint32_t ulReceiveOverruns;    /* samples dropped: the reader fell behind */
    uint32_t ulTransmitUnderruns;  /* milliseconds sent as silence while transmitting */
    uint32_t ulPacketErrors;       /* USB isochronous errors, both directions */
} RadioAudioStats_t;

typedef struct
{
    const char * pcName;
    bool ( * pxIsRunning )( void * pvAudio );
    uint32_t ( * pxGetSampleRate )( void * pvAudio );

    /* Non-blocking; return the number of samples moved.  A read stops
     * where receive samples were dropped, and pxReceiveHole() then returns
     * true once: the next sample read does not follow the last one. */
    uint32_t ( * pxReadReceive )( void * pvAudio,
                                  int16_t * psSamples,
                                  uint32_t ulMax );
    bool ( * pxReceiveHole )( void * pvAudio );
    uint32_t ( * pxWriteTransmit )( void * pvAudio,
                                    const int16_t * psSamples,
                                    uint32_t ulCount );
    uint32_t ( * pxTransmitSpace )( void * pvAudio );

    void ( * pxGetStats )( void * pvAudio,
                           RadioAudioStats_t * pxStats );
} RadioAudioOps_t;

typedef struct
{
    const RadioAudioOps_t * pxOps;
    void * pvAudio;
} RadioAudio_t;

#endif /* RADIO_AUDIO_H */
