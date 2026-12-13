/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The receive path between the control core and the modem core (on the
// DK1: the M4 and A7-0), in memory both see uncached (MCU SRAM3).
//
//   audio       the radio's receive audio, M4 to A7: a ring of signed 16-bit
//               mono samples at 48 kHz (its samples in their own block,
//               audio_samples(), its indices here).  341 ms deep: decoding
//               averages half of real time but a timing search can hold one
//               call for over 100 ms.  The M4 writes while the radio's
//               audio runs and nothing is transmitting; whenever it had to
//               drop or skip audio (a transmission, an overrun, the audio
//               restarting) it starts a new segment, so the decoder knows the
//               samples around it are not contiguous.
//   receptions  what A7-0 decoded, A7 to M4: the core's own reception
//               details (modem-core-full rx/reception.hpp), one per slot.
//
//   field                         written by   read by
//   magic, reception_drops        A7           M4
//   audio.head, segment...        M4           A7    (segment_head before segment)
//   audio.tail                    A7           M4
//   slot contents, then full=1    A7           M4
//   full=0                        M4           A7
//
// Neither core caches it (the A7 maps SRAM3 uncached, the M4 has no data
// cache), so each side needs only a memory barrier between writing data and
// publishing the index or flag that covers it.  Both images are 32-bit ARM
// EABI builds of the same compiler, so the structures lay out the same.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "modem/m141/rx/reception.hpp"

namespace rx_shared
{

inline constexpr std::uint32_t magic = 0x58525844U; // "DXRX": A7-0's receiver runs
inline constexpr std::size_t audio_samples = 16384U; // power of two: 341 ms at 48 kHz
inline constexpr std::size_t reception_slots = 3U;
inline constexpr std::size_t address_capacity = 16U; // 15 characters and a NUL

struct AudioRing
{
    volatile std::uint32_t head;            // samples ever written
    volatile std::uint32_t tail;            // samples ever read
    volatile std::uint32_t segment;         // 0 until the first write; changes at each discontinuity
    volatile std::uint32_t segment_head;    // head where the current segment starts
    volatile std::uint32_t dropped_samples; // the ring was full
    volatile std::uint32_t gap_events;      // segments started after the first
};

using AudioSamples = std::array<std::int16_t, audio_samples>;

struct ReceptionSlot
{
    volatile std::uint32_t full;
    std::uint8_t kind; // modem::m141::Ale2GReceptionKind
    std::uint32_t end_segment;
    std::uint64_t end_sample;
    std::array<char, address_capacity> origin;
    std::array<char, address_capacity> destination;
    modem::m141::Ale2GReceptionDetails details;
    // The assembled frame (modem::m141::Ale2GReceivedFrame) for the link
    // station: A7-0 keeps one per slot in its DDR, cleaned from its cache,
    // and gives the address both cores share. It stays put while the slot is
    // full. deliverable: complete, or intact with only its leading repeat
    // lost (Ale2GReception::deliverable, with recovery accepted).
    std::uint32_t frame_address;
    std::uint8_t deliverable;
};

struct Region
{
    volatile std::uint32_t magic;
    volatile std::uint32_t reception_drops; // all slots were full
    AudioRing audio;
    std::array<ReceptionSlot, reception_slots> receptions;
    // Counts A7-0 advances as it decodes, for the M4 station's signal hold:
    // an ALE word accepted, and a call or sounding concluded (slotted or
    // dropped; a partial frame is not counted).
    volatile std::uint32_t words_accepted;
    volatile std::uint32_t receptions_heard;
};

// This core's view of the region and of the audio ring's samples, or nullptr
// on a platform without them.
[[nodiscard]] Region* region() noexcept;
[[nodiscard]] AudioSamples* samples() noexcept;

} // namespace rx_shared
