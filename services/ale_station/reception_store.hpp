/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// What the station heard, kept for its reception events (ALE1 v1.0 section
// 9, event 1 reception).
//
// A7-0 decodes the radio's audio with modem-core-full's reception decoder
// and hands each reception over in full (link/rx_shared.hpp).  The station
// keeps a compact copy for as long as its event is in the event ring: one
// record per ring position, indexed by the event's sequence number like the
// ring itself, so a record is replaced exactly when its event is.  The copy
// keeps the first raw_word_capacity raw words (the rest are counted as
// omitted) and the first command_capacity commands (more marks the
// reception truncated).
//
// Portable C++, no allocation.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "events.hpp"
#include "modem/m141/rx/reception.hpp"

namespace ale_station
{

struct ReceptionRecord
{
    static constexpr std::size_t raw_word_capacity = 32U;
    static constexpr std::size_t command_capacity = 4U;
    static constexpr std::size_t address_capacity = 16U;

    // ReceivedCommand (section 9).  PeerLqa fields: present, then value.
    struct Command
    {
        std::uint8_t kind = 0; // 0 unknown, 1 AMD, 2 LQA
        std::uint32_t raw_word = 0;
        bool valid = false;
        std::array<char, modem::m141::Ale2GReceivedCommand::text_capacity> text{};
        bool has_lqa = false;
        bool lqa_requested = false;
        bool has_ber = false;
        bool has_sinad = false;
        bool has_multipath = false;
        std::uint8_t ber = 0;
        std::uint8_t sinad = 0;
        std::uint8_t multipath = 0;
    };

    std::uint8_t kind = 0;       // ObservationKind: 0 sounding, 1 call, 2 partial_frame
    std::uint8_t conclusion = 0; // 0 none, 1 TIS, 2 TWAS, 3 FROM
    std::uint16_t flags = 0;     // bit 0 origin_complete ... bit 6 group_call
    std::array<char, address_capacity> origin{};
    std::array<char, address_capacity> destination{};
    std::uint32_t confirmed_hz = 0; // 0: none
    std::uint32_t segment = 0;
    std::uint64_t first_sample = 0;
    std::uint64_t end_sample = 0;
    std::array<std::uint32_t, raw_word_capacity> raw_words{};
    std::uint8_t raw_word_count = 0;
    std::uint32_t raw_words_omitted = 0;
    std::array<Command, command_capacity> commands{};
    std::uint8_t command_count = 0;
    bool has_quality = false;
    std::uint8_t mean_votes = 0;
    std::uint32_t accepted_words = 0;
    bool has_snr = false;
    double snr_db = 0.0;
    std::uint32_t signal_symbols = 0;
    std::uint32_t baseline_symbols = 0;
};

// Reception flags (section 9).
namespace reception_flag
{
inline constexpr std::uint16_t origin_complete = 1U << 0U;
inline constexpr std::uint16_t destination_complete = 1U << 1U;
inline constexpr std::uint16_t chain_broken = 1U << 2U;
inline constexpr std::uint16_t truncated = 1U << 3U;
inline constexpr std::uint16_t acquired_mid_chain = 1U << 4U;
inline constexpr std::uint16_t invites_response = 1U << 5U;
inline constexpr std::uint16_t group_call = 1U << 6U;
} // namespace reception_flag

// The compact copy of one reception, heard on confirmed_hz (0: none).
[[nodiscard]] ReceptionRecord make_reception_record(std::uint8_t kind, const char* origin, const char* destination, std::uint32_t segment, std::uint64_t end_sample,
                                                    const modem::m141::Ale2GReceptionDetails& details, std::uint32_t confirmed_hz) noexcept;

class ReceptionStore
{
public:
    void put(std::uint64_t sequence, const ReceptionRecord& record) noexcept { mRecords[sequence % EventRing::capacity] = record; }
    [[nodiscard]] const ReceptionRecord& at(std::uint64_t sequence) const noexcept { return mRecords[sequence % EventRing::capacity]; }

private:
    std::array<ReceptionRecord, EventRing::capacity> mRecords{};
};

} // namespace ale_station
