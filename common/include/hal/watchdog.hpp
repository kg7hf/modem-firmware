/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// This core's hardware watchdog.
//
// Each core owns one watchdog.  Once started it cannot be stopped until the
// next reset; a missed feed resets the chip (or, where the hardware allows,
// this core's domain).  It is frozen while a debugger holds this core halted,
// so breakpoints never cause a reset.  The platform chooses the timeout: the
// hardware limits differ (the STM32MP157's M4 watchdog reaches only about
// 320 ms), and callers size their feed period from timeout_us().
//
// The os-frameworks supervisor (BasicWatchdog, through osfw::Board) is the
// only feeder once the scheduler runs.

#pragma once

#include <cstdint>

#include "hal/result.hpp"

namespace hal::watchdog
{

// Start the watchdog with the platform's timeout.  Call once, at board
// start-up, before the scheduler.  Fails if the hardware refused the setting.
[[nodiscard]] Result<void> start() noexcept;

// True once start() has succeeded.
[[nodiscard]] bool running() noexcept;

// The timeout start() applies, in microseconds.
[[nodiscard]] std::uint32_t timeout_us() noexcept;

// Restart the countdown.  Bounded; safe in a critical section.
void feed() noexcept;

} // namespace hal::watchdog
