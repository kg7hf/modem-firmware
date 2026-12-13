/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The radio's control, the C++ side (radio_civ.h has the C side): the
// station's scan steps, for the radio service.  Radio service task only.

#pragma once

#include <cstdint>

#include "radio_control/status.hpp"

namespace radio::civ
{

// One scan step to `hertz`, with VFO B parked at park_hz (0: no park).  The
// first step of a scan, or one with another park, prepares the scan first
// (ChannelControl::prepare_scan); then ChannelControl::tune.
[[nodiscard]] radio_control::Status tune(std::uint32_t hertz, std::uint32_t park_hz) noexcept;

// The scan stopped: ChannelControl::end_scan (split off, the tuner out).
// A no-op without a scan.
[[nodiscard]] radio_control::Status end_scan() noexcept;

// Key for a transmission on `hertz`, the channel last tuned:
// ChannelControl::prepare_key (split off, VFO A confirmed on the channel,
// the tuner in line), then Radio::key (the data path set, TX confirmed).
[[nodiscard]] radio_control::Status key(std::uint32_t hertz) noexcept;

// After a transmission, or a key that failed: receive recovered (forced
// first when the radio is not known to be transmitting), then the scan's
// receive arrangement back (ChannelControl::restore_scan_receive: the tuner
// out, and with a park, split on again).
[[nodiscard]] radio_control::Status end_transmission() noexcept;

} // namespace radio::civ
