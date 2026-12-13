/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The modem's links to the io/control core (common/include/link): the
// transmit render mailbox and frame block (tx_render.h) and the receive
// path's region and audio ring (rx_shared.hpp), on the AM64x in MSRAM
// 0x70180000 - 0x7019FFFF, uncached on the R5F (r5f_mpu.cpp region 6), at
// the same address for both cores (the M4F reaches it through its RAT's
// identity window).  The modem's large buffers stay in DDR.

#include <cstdint>

#include "link/rx_shared.hpp"

extern "C"
{
#include "link/tx_render.h"
}

namespace
{

constexpr std::uintptr_t shared_base = 0x7018'0000U;
constexpr std::uintptr_t shared_size = 0x2'0000U;
constexpr std::uintptr_t tx_render_offset = 0x0000U;
constexpr std::uintptr_t tx_frame_offset = 0x0400U;
constexpr std::uintptr_t rx_shared_offset = 0x0800U;
constexpr std::uintptr_t rx_audio_offset = 0x4000U;

static_assert(sizeof(TxRenderMailbox_t) <= tx_frame_offset - tx_render_offset, "the render mailbox fits");
static_assert(sizeof(TxRenderFrame_t) <= rx_shared_offset - tx_frame_offset, "the frame block fits");
static_assert(sizeof(rx_shared::Region) <= rx_audio_offset - rx_shared_offset, "the receive region fits");
static_assert(rx_audio_offset + sizeof(rx_shared::AudioSamples) <= shared_size, "the audio ring fits");

} // namespace

extern "C" TxRenderMailbox_t* pxTxRenderMailbox(void)
{
    return reinterpret_cast<TxRenderMailbox_t*>(shared_base + tx_render_offset);
}

extern "C" TxRenderFrame_t* pxTxRenderFrame(void)
{
    return reinterpret_cast<TxRenderFrame_t*>(shared_base + tx_frame_offset);
}

namespace rx_shared
{

Region* region() noexcept
{
    return reinterpret_cast<Region*>(shared_base + rx_shared_offset);
}

AudioSamples* samples() noexcept
{
    return reinterpret_cast<AudioSamples*>(shared_base + rx_audio_offset);
}

} // namespace rx_shared
