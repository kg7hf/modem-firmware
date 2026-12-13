/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Bringing a core up, and facts about the chip it runs on.

#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace hal::system
{

// Everything the core needs before the role creates its tasks: board
// peripherals, the console, and, on the boot core, a safe clock tree (any
// core or DMA master an earlier image left running is stopped first).  Call
// once, first thing in main(), before any other hal function.
void init() noexcept;

// Print a start-up banner: "<title> on <chip and core>", then the platform's
// state (clocks, part, supplies) where it has any to report.
void print_banner(std::string_view title) noexcept;

// This core's clock, in hertz.
[[nodiscard]] std::uint32_t core_clock_hz() noexcept;

// The chip's unique ID: 96 bits, as three 32-bit words, in the order the
// chip presents them.  Used for USB serial numbers.
using UniqueId = std::array<std::uint32_t, 3>;
[[nodiscard]] UniqueId unique_id() noexcept;

// An identity for this run of the firmware: nonzero, and different after
// every restart (from the chip's random number generator).  The PC link's
// boot ID.  The same value on every call.
[[nodiscard]] std::uint64_t boot_id() noexcept;

// Why the chip last reset, as the boot core sees it.
enum class ResetCause
{
    power_on,  // power applied (or brown-out)
    reset_pin, // the reset pin or button (or a debug probe pulsing it)
    watchdog,  // a hardware watchdog expired
    software,  // a software or debugger reset request
    other,     // anything else the chip reports
};

// Read (and clear, so the next boot sees only its own cause) the chip's
// reset flags.  Boot core only; call once, after init().
[[nodiscard]] ResetCause reset_cause() noexcept;

[[nodiscard]] constexpr const char* to_string(const ResetCause cause) noexcept
{
    switch (cause)
    {
    case ResetCause::power_on:
        return "power-on";
    case ResetCause::reset_pin:
        return "reset pin";
    case ResetCause::watchdog:
        return "watchdog";
    case ResetCause::software:
        return "software";
    case ResetCause::other:
        break;
    }

    return "other";
}

} // namespace hal::system
