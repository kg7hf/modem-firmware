/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The control core's end of the transmit render mailbox (render_client.hpp).

#include "render_client.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>

namespace ale_station
{

bool RenderClient::ready() const noexcept
{
    return mBox != nullptr && mBox->magic == txrMAGIC;
}

void RenderClient::request_sounding(const bool invite, const std::string_view own_address, const std::uint32_t duration_s) noexcept
{
    if (mBox == nullptr)
    {
        return;
    }

    mBox->kind = invite ? txrKIND_SOUNDING_TIS : txrKIND_SOUNDING_TWAS;
    mBox->duration_s = duration_s;
    const std::size_t length = std::min(own_address.size(), static_cast<std::size_t>(txrOWN_ADDRESS_MAX - 1U));
    std::memset(mBox->own_address, 0, sizeof(mBox->own_address));
    std::memcpy(mBox->own_address, own_address.data(), length);
    submit();
}

bool RenderClient::request_frame(const std::span<const std::uint32_t> words, const std::uint32_t scanning_words, const std::uint32_t duration_s) noexcept
{
    if (mBox == nullptr || mFrame == nullptr || words.empty() || words.size() > txrFRAME_WORDS_MAX || scanning_words > words.size())
    {
        return false;
    }

    std::copy(words.begin(), words.end(), mFrame->words);
    mFrame->count = static_cast<std::uint32_t>(words.size());
    mFrame->scanning_words = scanning_words;
    mBox->kind = (scanning_words != 0U) ? txrKIND_SCANNING_CALL : txrKIND_FRAME;
    mBox->duration_s = duration_s;
    submit();
    return true;
}

void RenderClient::submit() noexcept
{
    // A new number, never 0 and never the one the modem core last answered.
    mRequest = mBox->done + 1U;

    if (mRequest == 0U)
    {
        mRequest = 1U;
    }

    std::atomic_thread_fence(std::memory_order_seq_cst); // the fields before the request
    mBox->request = mRequest;
}

RenderClient::Reply RenderClient::reply() const noexcept
{
    if (mBox == nullptr || mRequest == 0U || mBox->done != mRequest)
    {
        return {};
    }

    std::atomic_thread_fence(std::memory_order_seq_cst); // done before the answer it publishes
    Reply out{};
    out.done = true;
    out.ok = mBox->status == 0 && mBox->count != 0U;

    if (out.ok)
    {
        out.samples = reinterpret_cast<const std::int16_t*>(static_cast<std::uintptr_t>(mBox->samples));
        out.count = mBox->count;
    }
    else
    {
        const char* const end = std::find(mBox->error, mBox->error + txrERROR_MAX, '\0');
        out.error = std::string_view{mBox->error, static_cast<std::size_t>(end - mBox->error)};
    }

    return out;
}

} // namespace ale_station
