/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The receive path's shared region (common/include/link/rx_shared.hpp) on
// the STM32MP15: in MCU SRAM3 after the transmit render mailbox, which each
// core sees at its own address (memory_map.h).  Built into the A7's stage 2
// and the M4.

#include "link/rx_shared.hpp"

extern "C"
{
#include "link/tx_render.h"
#include "memory_map.h"
}

static_assert(mmRX_SHARED_OFFSET >= mmTX_RENDER_OFFSET + sizeof(TxRenderMailbox_t), "the receive region follows the render mailbox");
static_assert(mmRX_SHARED_OFFSET + sizeof(rx_shared::Region) <= mmTX_FRAME_OFFSET, "the receive region ends before the outgoing frame block");
static_assert(sizeof(rx_shared::AudioSamples) == mmRX_AUDIO_SIZE && mmRX_AUDIO_OFFSET + mmRX_AUDIO_SIZE <= mmSRAM3_SIZE, "the audio ring fills the top of SRAM3");

namespace rx_shared
{

Region* region() noexcept
{
#if defined(CORE_CA7)
    return reinterpret_cast<Region*>(mmSHARED_A7 + mmRX_SHARED_OFFSET);
#else
    return reinterpret_cast<Region*>(mmSHARED_M4 + mmRX_SHARED_OFFSET);
#endif
}

AudioSamples* samples() noexcept
{
#if defined(CORE_CA7)
    return reinterpret_cast<AudioSamples*>(mmSHARED_A7 + mmRX_AUDIO_OFFSET);
#else
    return reinterpret_cast<AudioSamples*>(mmSHARED_M4 + mmRX_AUDIO_OFFSET);
#endif
}

} // namespace rx_shared
