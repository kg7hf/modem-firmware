/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Bounded USB control requests for the radio task.
 *
 * TinyUSB 0.21's blocking host requests (complete_cb NULL) wait without a
 * time limit.  A device that stays connected but never completes a request
 * would hold the radio task, and with it the software TX limit, forever.
 * Every request the radio task makes is therefore started with
 * vUsbRequestComplete as its callback and waited for with a deadline:
 *
 *     const uintptr_t xToken = xUsbRequestBegin();
 *     ok = xUsbRequestWait( tuh_cdc_set_control_line_state( idx, 0, vUsbRequestComplete, xToken ),
 *                           xToken, usbreqTIMEOUT_MS, NULL );
 *
 * A completion that arrives after its wait gave up carries an old token and
 * is ignored.  The buffers of such a request must stay valid (they are all
 * static).  One requester task at a time: the radio task.
 *
 * What a timeout leaves behind: TinyUSB still holds that control request,
 * so later requests to the device may fail at once; the caller treats the
 * device as failed (link not open, TX refused) and the task carries on.
 */

#ifndef USB_REQUEST_H
#define USB_REQUEST_H

#include <stdbool.h>
#include <stdint.h>

#include "tusb.h"

#define usbreqTIMEOUT_MS    1000U   /* a control request normally completes in a few ms */

void vUsbRequestInit( void );

/* The token for the next request. */
uintptr_t xUsbRequestBegin( void );

/* tuh_xfer_cb_t for every bounded request. */
void vUsbRequestComplete( tuh_xfer_t * pxXfer );

/* xStarted: what the TinyUSB call returned.  True when the request completed
 * with success before the deadline; *pxResult (optional) gets its result,
 * or XFER_RESULT_TIMEOUT. */
bool xUsbRequestWait( bool xStarted,
                      uintptr_t xToken,
                      uint32_t ulTimeoutMs,
                      xfer_result_t * pxResult );

#endif /* USB_REQUEST_H */
