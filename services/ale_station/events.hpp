/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The station's event ring (ALE1 v1.0 section 9): RAM only, the most recent
// `capacity` events of this boot.
//
// Five kinds are published today: reception (what A7-0 decoded; its body
// is in the ReceptionStore under the same sequence), link_transition and
// peer_lqa (the station's calls), config_change (an activation or a save)
// and health (a scan fault, a controller loss).  Each event is kept in its
// own small form, with its UTC frozen when it is published, and encoded as
// an EventRecord when ReadEvents asks.  Sequence numbers start at 1 and
// never wrap; nothing is dropped except by overwriting the oldest.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "station.hpp"

namespace ale_station
{

struct Event
{
    std::uint16_t kind = 0; // 1 reception, 3 link_transition, 5 peer_lqa, 6 config_change, 7 health
    std::uint64_t sequence = 0;
    std::uint64_t monotonic_us = 0;
    std::uint64_t channel_generation = 0;

    // What monotonic_us is (section 9): 0 when it happened, 1 when the audio
    // was captured, 2 only when it was published.  A reception has its
    // capture time when the station can place its sample position, else 2.
    std::uint8_t time_basis = 0;
    bool has_time_uncertainty = false;
    std::uint32_t time_uncertainty_us = 0;

    // UTC at monotonic_us, frozen at publication (absent without a mapping
    // that covers that instant, and for basis 2).
    bool has_utc = false;
    std::int64_t unix_ms = 0;
    std::uint64_t utc_revision = 0;
    bool has_uncertainty = false;
    std::uint32_t uncertainty_ms = 0;

    // config_change
    std::uint64_t active_revision = 0;
    std::uint64_t saved_revision = 0;
    std::uint8_t active_policy = 0;
    std::uint8_t saved_policy = 0;
    std::uint8_t persistence = 0;

    // health
    std::uint8_t severity = 0;
    std::uint16_t status = 0;
    std::uint16_t inhibit = 0;
    std::string_view diagnostic; // a string literal

    // link_transition, peer_lqa
    LinkTransition transition{};
    PeerReport peer_report{};
};

class EventRing
{
public:
    static constexpr std::size_t capacity = 32;

    // Give the event its sequence number and keep it; the number.
    std::uint64_t publish(Event event) noexcept
    {
        event.sequence = ++mPublished;
        mRing[event.sequence % capacity] = event;
        return event.sequence;
    }

    // Empty (the ring may be in memory nothing zeroed).
    void clear() noexcept { mPublished = 0; }

    // The next sequence number, and the oldest one retained.
    [[nodiscard]] std::uint64_t next() const noexcept { return mPublished + 1U; }
    [[nodiscard]] std::uint64_t first_retained() const noexcept { return (mPublished >= capacity) ? mPublished + 1U - capacity : 1U; }

    // The retained event with this sequence number.
    [[nodiscard]] const Event& at(const std::uint64_t sequence) const noexcept { return mRing[sequence % capacity]; }

private:
    std::array<Event, capacity> mRing{};
    std::uint64_t mPublished = 0;
};

} // namespace ale_station
