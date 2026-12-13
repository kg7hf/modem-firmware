/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The transmit render mailbox (common/include/link/tx_render.h) on the
 * STM32MP15: in MCU SRAM3, after the boot hand-off block, which each core
 * sees at its own address (memory_map.h).  Built into the A7's stage 2 and
 * the M4.
 */

#include "link/tx_render.h"
#include "m4_handoff.h"
#include "memory_map.h"

_Static_assert( mmTX_RENDER_OFFSET >= sizeof( M4Handoff_t ), "the mailbox follows the boot hand-off block" );
_Static_assert( mmTX_RENDER_OFFSET + sizeof( TxRenderMailbox_t ) <= mmRX_SHARED_OFFSET, "the mailbox ends before the receive region" );
_Static_assert( sizeof( TxRenderFrame_t ) <= mmTX_FRAME_SIZE && mmTX_FRAME_OFFSET + mmTX_FRAME_SIZE <= mmRX_AUDIO_OFFSET,
                "the frame block fits before the receive audio ring" );

TxRenderFrame_t * pxTxRenderFrame( void )
{
    #if defined( CORE_CA7 )
        return ( TxRenderFrame_t * ) ( mmSHARED_A7 + mmTX_FRAME_OFFSET );
    #else
        return ( TxRenderFrame_t * ) ( mmSHARED_M4 + mmTX_FRAME_OFFSET );
    #endif
}

TxRenderMailbox_t * pxTxRenderMailbox( void )
{
    #if defined( CORE_CA7 )
        return ( TxRenderMailbox_t * ) ( mmSHARED_A7 + mmTX_RENDER_OFFSET );
    #else
        return ( TxRenderMailbox_t * ) ( mmSHARED_M4 + mmTX_RENDER_OFFSET );
    #endif
}
