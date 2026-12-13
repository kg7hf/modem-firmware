/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// What the station heard (reception_store.hpp).

#include "reception_store.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace ale_station
{

namespace
{

using modem::m141::Ale2GReceivedCommand;
using modem::m141::Ale2GReceptionDetails;

[[nodiscard]] std::uint8_t narrow_u8(const std::size_t value) noexcept
{
    return static_cast<std::uint8_t>(std::min<std::size_t>(value, std::numeric_limits<std::uint8_t>::max()));
}

[[nodiscard]] std::uint32_t narrow_u32(const std::size_t value) noexcept
{
    return static_cast<std::uint32_t>(std::min<std::size_t>(value, std::numeric_limits<std::uint32_t>::max()));
}

[[nodiscard]] std::uint16_t flags_of(const Ale2GReceptionDetails& d) noexcept
{
    std::uint16_t flags = 0U;
    flags = static_cast<std::uint16_t>(flags | (d.origin_complete ? reception_flag::origin_complete : 0U));
    flags = static_cast<std::uint16_t>(flags | (d.destination_complete ? reception_flag::destination_complete : 0U));
    flags = static_cast<std::uint16_t>(flags | (d.chain_broken ? reception_flag::chain_broken : 0U));
    flags = static_cast<std::uint16_t>(flags | (d.truncated ? reception_flag::truncated : 0U));
    flags = static_cast<std::uint16_t>(flags | (d.acquired_mid_chain ? reception_flag::acquired_mid_chain : 0U));
    flags = static_cast<std::uint16_t>(flags | (d.invites_response ? reception_flag::invites_response : 0U));
    flags = static_cast<std::uint16_t>(flags | (d.group_call ? reception_flag::group_call : 0U));
    return flags;
}

[[nodiscard]] ReceptionRecord::Command command_of(const Ale2GReceivedCommand& c) noexcept
{
    ReceptionRecord::Command out{};
    out.kind = static_cast<std::uint8_t>(c.kind);
    out.raw_word = c.raw_word;
    out.valid = c.valid;
    out.text = c.text;

    if (c.peer_lqa)
    {
        out.has_lqa = true;
        out.lqa_requested = c.peer_lqa->report_requested;
        out.has_ber = c.peer_lqa->ber_code.has_value();
        out.has_sinad = c.peer_lqa->sinad_db.has_value();
        out.has_multipath = c.peer_lqa->multipath_ms.has_value();
        out.ber = narrow_u8(c.peer_lqa->ber_code.value_or(0U));
        out.sinad = narrow_u8(c.peer_lqa->sinad_db.value_or(0U));
        out.multipath = narrow_u8(c.peer_lqa->multipath_ms.value_or(0U));
    }

    return out;
}

void copy_address(std::array<char, ReceptionRecord::address_capacity>& to, const char* const from) noexcept
{
    to.fill('\0');
    std::strncpy(to.data(), from, to.size() - 1U);
}

} // namespace

ReceptionRecord make_reception_record(const std::uint8_t kind, const char* const origin, const char* const destination, const std::uint32_t segment, const std::uint64_t end_sample,
                                      const Ale2GReceptionDetails& details, const std::uint32_t confirmed_hz) noexcept
{
    ReceptionRecord r{};
    r.kind = kind;
    r.conclusion = static_cast<std::uint8_t>(details.conclusion);
    r.flags = flags_of(details);
    copy_address(r.origin, origin);
    copy_address(r.destination, destination);
    r.confirmed_hz = confirmed_hz;
    r.segment = segment;
    r.first_sample = details.first_sample;
    r.end_sample = end_sample;

    const std::size_t words = std::min(details.raw_word_count, r.raw_words.size());
    std::copy_n(details.raw_words.begin(), words, r.raw_words.begin());
    r.raw_word_count = narrow_u8(words);
    r.raw_words_omitted = narrow_u32(details.raw_words_omitted + (details.raw_word_count - words));

    const std::size_t commands = std::min(details.command_count, r.commands.size());
    for (std::size_t i = 0; i < commands; ++i)
    {
        r.commands[i] = command_of(details.commands[i]);
    }
    r.command_count = narrow_u8(commands);

    if (commands < details.command_count)
    {
        r.flags = static_cast<std::uint16_t>(r.flags | reception_flag::truncated);
    }

    if (details.local_quality)
    {
        r.has_quality = true;
        r.mean_votes = narrow_u8(details.local_quality->mean_vote_disagreements);
        r.accepted_words = narrow_u32(details.local_quality->word_count);
    }

    if (details.estimated_snr && std::isfinite(details.estimated_snr->db))
    {
        r.has_snr = true;
        r.snr_db = details.estimated_snr->db;
        r.signal_symbols = narrow_u32(details.estimated_snr->signal_symbols);
        r.baseline_symbols = narrow_u32(details.estimated_snr->minimum_baseline_symbols);
    }

    return r;
}

} // namespace ale_station
