/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The receive path's shared region (common/include/link/rx_shared.hpp) on
// the i.MX RT1176: in the shared OCRAM after the transmit render mailbox,
// at the same address for both cores (memory_map.h). Built into both images.

#include "link/rx_shared.hpp"

extern "C"
{
#include "link/tx_render.h"
#include "memory_map.h"
}

static_assert(mmRX_SHARED_OFFSET >= mmTX_RENDER_OFFSET + sizeof(TxRenderMailbox_t), "the receive region follows the render mailbox");
static_assert(mmRX_SHARED_OFFSET + sizeof(rx_shared::Region) <= mmTX_FRAME_OFFSET, "the receive region ends before the outgoing frame block");
static_assert(sizeof(rx_shared::AudioSamples) == mmRX_AUDIO_SIZE && mmRX_AUDIO_OFFSET + mmRX_AUDIO_SIZE <= mmSHARED_SIZE, "the audio ring fills the top of the shared area");

namespace rx_shared
{

Region* region() noexcept
{
    return reinterpret_cast<Region*>(mmSHARED_BASE + mmRX_SHARED_OFFSET);
}

AudioSamples* samples() noexcept
{
    return reinterpret_cast<AudioSamples*>(mmSHARED_BASE + mmRX_AUDIO_OFFSET);
}

} // namespace rx_shared
