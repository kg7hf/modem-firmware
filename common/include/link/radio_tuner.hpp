/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The radio tuner: how the control role asks for the radio's frequency.
//
// Only the radio service talks to the radio's control port (CI-V on the
// DK1), so the role that owns it (io) provides this and attaches it here;
// the control role's ALE station uses it to scan.  On an image with no radio
// nothing is attached, and the station reports the radio not ready.
//
// One request is in flight at a time: the caller starts one with a nonzero
// request number and waits until result() carries that number.
//
// A tune is a scan step.  The radio service takes the station's steps
// around scanning (radio-control-full's ChannelControl): the first tune of a
// scan, or one with another park frequency, first prepares the scan (split
// off, the tuner out, and with a park, VFO B parked there and split on);
// each tune then sets the frequency on VFO A and USB mode, each confirmed by
// read-back, with the tuner out on that band.  end_scan() undoes the
// preparation when the scan stops.
//
// A transmission is keyed on the channel last tuned (split off, the tuner
// in), its samples sent through the radio's audio, and the radio unkeyed
// once they have played, with the scan's receive arrangement restored.
// abort_transmit() cuts one short (StopAle, TX disabled, controller loss):
// it still ends in the checked unkey. A failed recovery keeps the operation
// and samples owned while the provider retries. If recovery cannot be
// confirmed, its required task faults and no completion is published; the
// caller must not reuse samples just because its own deadline expired.

#pragma once

#include <cstdint>

namespace radio_tuner
{

struct Result
{
    std::uint32_t request = 0; // the request this answers; 0: none yet
    bool ok = false;           // a tune: the radio confirmed hertz, in USB; an end: the radio is simplex again;
                               // a transmission: every sample played and the radio back in receive
    std::uint32_t hertz = 0;   // a tune's frequency; 0 for an end
};

struct Tuner
{
    // The radio is connected and has confirmed receive.
    bool (*ready)() noexcept;

    // Start a scan step to `hertz`, with VFO B parked at park_hz (0: no
    // park); false if it was not taken (try again later).  Never blocks.
    bool (*tune)(std::uint32_t request, std::uint32_t hertz, std::uint32_t park_hz) noexcept;

    // End the scan's preparation: split off, the tuner out.  false if it was
    // not taken (try again later).  Never blocks.
    bool (*end_scan)(std::uint32_t request) noexcept;

    // Key on `hertz` and send `count` signed 16-bit mono samples at the
    // radio's audio rate (48 kHz), which stay valid until the result; false
    // if it was not taken (try again later).  Never blocks.
    bool (*transmit)(std::uint32_t request, std::uint32_t hertz, const std::int16_t* samples, std::uint32_t count) noexcept;

    // Cut the transmission in progress short.  Never blocks.
    void (*abort_transmit)() noexcept;

    // The radio's audio can carry a transmission.
    bool (*can_transmit)() noexcept;

    // The last finished request.
    Result (*result)() noexcept;
};

// The provider, once, before the scheduler starts.
void attach(const Tuner& tuner) noexcept;

// The attached tuner, or nullptr.
[[nodiscard]] const Tuner* attached() noexcept;

} // namespace radio_tuner
