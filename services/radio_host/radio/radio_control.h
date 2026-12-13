/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Radio abstraction for the radio host's C code: the radio's control-port
 * byte link, and the status and state words its C side logs.
 *
 *   RadioLink_t     a byte link to the radio's control port (the IC-9100's
 *                   CI-V CP2102 today; a UART or another USB bridge later).
 *   radio_civ.h     the radio's control: radio-control-full's brand-neutral
 *                   radio_control::Radio (IcomCiv for CI-V radios) and its
 *                   ChannelControl, the station's steps around scanning and
 *                   keying (externals/radio-control-full, shared with
 *                   modem-terminal).
 *   radio_audio.h   the receive/transmit sample path (USB audio or the
 *                   on-board codec's AUX input).
 *
 * One task drives the radio's control: CI-V acknowledgments carry no
 * request ID, so the control port is never shared or pipelined.
 */

#ifndef RADIO_CONTROL_H
#define RADIO_CONTROL_H

#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    eRadioOK = 0,
    eRadioBusy,               /* refused: may be transmitting, or input busy */
    eRadioTimeout,            /* no reply within the bounded deadline */
    eRadioIOError,            /* link failure, rejected command, or a read-back mismatch */
    eRadioInvalidArgument,
    eRadioUnavailable,        /* radio did not confirm the state an operation needs */
    eRadioNotConnected        /* no control link (radio unplugged or not enumerated) */
} RadioStatus_t;

/* Same states, same meaning as radio_control::RadioControlState. */
typedef enum
{
    eRadioStateDisabled = 0,
    eRadioStateDisconnected,
    eRadioStatePreparing,
    eRadioStateTransmitting,
    eRadioStateRestoring,
    eRadioStateReceive,
    eRadioStateFault,
    eRadioStateUnknown        /* TX state not confirmed: inhibit TX physically */
} RadioState_t;

/*-----------------------------------------------------------
 * Control-port byte link.
 *----------------------------------------------------------*/
typedef struct
{
    /* True once the port is configured (line coding set, control lines
     * deasserted).  Nothing writes to a link that is not open. */
    bool ( * pxIsOpen )( void * pvLink );

    /* Non-blocking: copies up to ulLength bytes already received, returns
     * the count (0 if none), or -1 if the link has gone. */
    int32_t ( * pxRead )( void * pvLink,
                          uint8_t * pucBuffer,
                          uint32_t ulLength );

    /* Writes all of the bytes or fails within ulTimeoutMs. */
    bool ( * pxWrite )( void * pvLink,
                        const uint8_t * pucBuffer,
                        uint32_t ulLength,
                        uint32_t ulTimeoutMs );

    void * pvLink;
} RadioLink_t;

const char * pcRadioStatusText( RadioStatus_t xStatus );
const char * pcRadioStateText( RadioState_t xState );

#endif /* RADIO_CONTROL_H */
