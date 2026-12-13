/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Isochronous streams on an EHCI, for USB audio (our addition to the TinyUSB
 * EHCI driver, which has none; implemented in ehci_fixed.c).
 *
 * Full/low-speed devices behind a transaction translator only (split
 * transactions, siTDs): a high-speed hub's TT (the DK1's USB2514, with the
 * IC-9100's full-speed hub below it), or the embedded TT of a ChipIdea root
 * port (the RT1170).  High-speed isochronous (iTDs) is not implemented.
 *
 * A stream is a ring of EHCI_ISO_RING siTDs, one per frame (1 ms), each
 * linked into every EHCI_ISO_RING-th slot of the frame list.  Every
 * completed siTD raises the EHCI interrupt; the callback runs there, in
 * frame order, and the siTD is re-armed for EHCI_ISO_RING frames later:
 *
 *   IN  (device to host)  cb(ctx, packet, received_length); return ignored.
 *                         received_length is 0 for a frame with an error.
 *   OUT (host to device)  cb(ctx, buffer, max_packet) fills the next
 *                         packet and returns its length (0 is allowed).
 *
 * The callback must be quick and must not block.
 */

#ifndef EHCI_ISO_H
#define EHCI_ISO_H

#include <stdbool.h>
#include <stdint.h>

#define EHCI_ISO_STREAM_MAX    2      /* audio in + audio out */
#define EHCI_ISO_RING          8      /* frames of re-arm slack */
#define EHCI_ISO_PACKET_MAX    256    /* bytes; 48 kHz stereo 16-bit is 192 */

typedef uint16_t (* ehci_iso_cb_t)( void * ctx, uint8_t * buffer, uint16_t length );

typedef struct
{
    uint32_t packets;
    uint32_t errors;           /* transaction, babble, buffer or missed-microframe */
    uint32_t bytes;
} ehci_iso_stats_t;

/* Opens and starts a stream.  Returns its id (>= 0) or -1. */
int ehci_iso_open( uint8_t daddr,
                   uint8_t ep_addr,
                   uint16_t max_packet,
                   ehci_iso_cb_t cb,
                   void * ctx );

/* Stops the stream; returns once the controller can no longer touch it.
 * Task context only. */
void ehci_iso_close( int stream );

/* Closes every stream of a device (it was unplugged). */
void ehci_iso_close_device( uint8_t daddr );

void ehci_iso_stats_get( int stream,
                         ehci_iso_stats_t * stats );

#endif /* EHCI_ISO_H */
