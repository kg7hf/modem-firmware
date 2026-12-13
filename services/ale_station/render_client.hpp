/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The control core's end of the transmit render mailbox (link/tx_render.h):
// it asks the modem core for a transmission's audio and collects the answer.
//
// One request at a time, never blocking: request() posts it, reply() says
// when the modem core has answered.  Without a mailbox (a platform with no
// modem core to ask), or before the modem core's render service is up,
// ready() is false.
//
// Portable C++: the mailbox's address comes from the platform
// (pxTxRenderMailbox()).

#pragma once

#include <cstdint>
#include <span>
#include <string_view>

#include "link/tx_render.h"

namespace ale_station
{

class RenderClient
{
public:
    struct Reply
    {
        bool done = false;                  // the modem core answered the last request
        bool ok = false;                    // and rendered it
        const std::int16_t* samples = nullptr;
        std::uint32_t count = 0;
        std::string_view error;             // why not, when done and not ok
    };

    // frame: the outgoing frame block (pxTxRenderFrame()), or nullptr.
    RenderClient(TxRenderMailbox_t* mailbox, TxRenderFrame_t* frame) noexcept : mBox{mailbox}, mFrame{frame} {}

    [[nodiscard]] bool ready() const noexcept;

    // A TWAS (invite false) or TIS sounding from own_address, duration_s long.
    void request_sounding(bool invite, std::string_view own_address, std::uint32_t duration_s) noexcept;
    // A link station frame (24-bit words): played once, or, with
    // scanning_words nonzero, a scanning call whose leading scanning_words
    // words are repeated to fill duration_s. False if it cannot be asked
    // (no frame block, or too many words); nothing is requested then.
    [[nodiscard]] bool request_frame(std::span<const std::uint32_t> words, std::uint32_t scanning_words, std::uint32_t duration_s) noexcept;

    [[nodiscard]] Reply reply() const noexcept;

private:
    void submit() noexcept;

    TxRenderMailbox_t* mBox;
    TxRenderFrame_t* mFrame;
    std::uint32_t mRequest = 0;
};

} // namespace ale_station
