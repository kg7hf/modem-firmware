/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The transmit render mailbox (common/include/link/tx_render.h) on the
 * i.MX RT1176: in the shared OCRAM after the boot hand-off block, at the
 * same address for both cores (memory_map.h). Built into both images.
 */

#include "link/tx_render.h"
#include "m4_handoff.h"
#include "memory_map.h"

_Static_assert( mmTX_RENDER_OFFSET >= sizeof( M4Handoff_t ), "the mailbox follows the boot hand-off block" );
_Static_assert( mmTX_RENDER_OFFSET + sizeof( TxRenderMailbox_t ) <= mmRX_SHARED_OFFSET, "the mailbox ends before the receive region" );
_Static_assert( sizeof( TxRenderFrame_t ) <= mmTX_FRAME_SIZE && mmTX_FRAME_OFFSET + mmTX_FRAME_SIZE <= mmRX_AUDIO_OFFSET,
                "the frame block fits before the receive audio ring" );

TxRenderMailbox_t * pxTxRenderMailbox( void )
{
    return ( TxRenderMailbox_t * ) ( mmSHARED_BASE + mmTX_RENDER_OFFSET );
}

TxRenderFrame_t * pxTxRenderFrame( void )
{
    return ( TxRenderFrame_t * ) ( mmSHARED_BASE + mmTX_FRAME_OFFSET );
}
