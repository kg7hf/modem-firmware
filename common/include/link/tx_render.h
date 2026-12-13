/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The transmit render mailbox: how the control core asks the modem core to
 * render a transmission (on the DK1: the M4 asks A7-0).
 *
 * One request at a time.  The modem core renders the transmission into its
 * own large RAM (DDR on the DK1) as signed 16-bit mono PCM at 48 kHz, makes
 * it visible to the other core (a data cache clean), and answers with the
 * samples' address and count.  The samples stay valid until the next
 * request.
 *
 *   field                     written by     read by
 *   magic                     modem core     control core  (its render service is up)
 *   request..own_address      control core   modem core    (request written last)
 *   done..error               modem core     control core  (done written last)
 *
 * The block is in memory both cores see uncached (MCU SRAM3 on the DK1;
 * the M4 has no data cache), so each side needs only a memory barrier
 * between writing the fields and publishing request or done.
 *
 * Plain C: both images include it.
 */

#ifndef TX_RENDER_H
#define TX_RENDER_H

#include <stdint.h>

#define txrMAGIC                0x52445854UL   /* "TXDR" */

#define txrKIND_SOUNDING_TWAS   0UL            /* a sounding that rejects responses */
#define txrKIND_SOUNDING_TIS    1UL            /* a sounding that invites them */
#define txrKIND_FRAME           2UL            /* the frame block's words, played once (a response, an acknowledgment) */
#define txrKIND_SCANNING_CALL   3UL            /* the frame block as a scanning call: its first scanning_words
                                                * words repeated to fill duration_s, then the rest */

#define txrFRAME_WORDS_MAX      64U            /* modem::m141::ale_max_frame_words */

#define txrOWN_ADDRESS_MAX      16U            /* 15 characters and a NUL */
#define txrERROR_MAX            64U

typedef struct
{
    volatile uint32_t magic;

    volatile uint32_t request;                 /* nonzero; a new number per request */
    uint32_t kind;                             /* txrKIND_* */
    uint32_t duration_s;                       /* the sounding's length, 5..60 s */
    char own_address[ txrOWN_ADDRESS_MAX ];

    volatile uint32_t done;                    /* = request once the fields below answer it */
    int32_t status;                            /* 0: rendered */
    uint32_t samples;                          /* the PCM's address, the same for both cores */
    uint32_t count;                            /* samples */
    char error[ txrERROR_MAX ];                /* why it failed, NUL-terminated */
} TxRenderMailbox_t;

/* The frame a txrKIND_FRAME or txrKIND_SCANNING_CALL request renders: the
 * link station's outgoing frame, as 24-bit ALE words.  Written by the control
 * core before the request, read by the modem core while serving it. */
typedef struct
{
    uint32_t count;                            /* words, 1..txrFRAME_WORDS_MAX */
    uint32_t scanning_words;                   /* txrKIND_SCANNING_CALL: the leading words to repeat */
    uint32_t words[ txrFRAME_WORDS_MAX ];
} TxRenderFrame_t;

#ifdef __cplusplus
extern "C" {
#endif

/* This core's view of the mailbox, or NULL on a platform without one. */
TxRenderMailbox_t * pxTxRenderMailbox( void );

/* The frame block, or NULL on a platform without the mailbox. */
TxRenderFrame_t * pxTxRenderFrame( void );

#ifdef __cplusplus
}
#endif

#endif /* TX_RENDER_H */
