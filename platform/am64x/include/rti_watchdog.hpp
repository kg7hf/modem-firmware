/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// An AM64x core's watchdog: its RTI's digital windowed watchdog (DWWD),
// whose expiry an ESM turns into a reset.  Shared by the R5F
// (r5f/watchdog_rti.cpp: RTI8, ESM0, a MAIN warm reset) and the M4F
// (m4f/watchdog_mcu_rti.cpp: MCU_RTI0, MCU_ESM0, a device warm reset).
//
// Why an ESM.  On the AM64x an RTI cannot reset the chip itself (TI's
// driver: "Reset is not supported on AM64x"); its violation line goes to an
// ESM as a pulse event.  So the DWWD runs in its interrupt reaction (as
// TI's SDL examples do), the event is set to raise the ESM's high-priority
// interrupt and drive its error output, and the domain's RST_CTRL bit
// "ESM_ERROR_RST_EN_Z" (1 after every warm reset) is cleared, so that the
// ESM resets the domain.  Both enables are needed: measured 2026-12-12 on
// ESM0, the error output alone (asserted, reset enabled) did not reset;
// the event's high-priority interrupt did, at once.
//
// Much of an ESM survives a warm reset (event enables, the latched event,
// the asserted error pin; only its global enable and RST_CTRL's bit return
// to off), so arm() first clears the old event and pin state and refuses to
// arm the reset while anything is still pending: it would reset at once.
//
// Timing: the timeout is (DWDPRLD + 1) x 2^13 RTI clocks (12-bit preload);
// RTIGCTRL.COS = 0 stops the counter while a debugger halts the core.
// Debug-port (JTAG) writes to an RTI are ignored, so an expiry can only be
// provoked from the core itself.

#pragma once

#include <cstdint>
#include <expected>

#include "hal/result.hpp"
#include "hal/time.hpp"

namespace rti_watchdog
{

struct Instance
{
    std::uintptr_t rti;            // the RTI, as this core addresses it
    std::uintptr_t esm;            // its ESM
    std::uint32_t esm_event;       // the RTI's WWD event at that ESM
    std::uintptr_t rst_ctrl;       // the domain's RST_CTRL
    std::uintptr_t kick0;          // RST_CTRL's partition kick registers
    std::uint32_t esm_reset_bit;   // ESM_ERROR_RST_EN_Z in RST_CTRL
};

namespace detail
{

[[nodiscard]] inline volatile std::uint32_t& reg(const std::uintptr_t address) noexcept
{
    return *reinterpret_cast<volatile std::uint32_t*>(address);
}

// RTI (SDK cslr_rti.h, watchdog v1).
inline constexpr std::uintptr_t gctrl = 0x00U;
inline constexpr std::uintptr_t dwdctrl = 0x90U;
inline constexpr std::uintptr_t dwdprld = 0x94U;
inline constexpr std::uintptr_t wdstatus = 0x98U;
inline constexpr std::uintptr_t wdkey = 0x9CU;
inline constexpr std::uintptr_t wwdrxnctrl = 0xA4U;
inline constexpr std::uintptr_t wwdsizectrl = 0xA8U;

inline constexpr std::uint32_t gctrl_cos = 1U << 15U;      // continue on suspend
inline constexpr std::uint32_t dwd_enable = 0xA985'59DAU;
inline constexpr std::uint32_t wdstatus_clear = 0xFFU;
inline constexpr std::uint32_t reaction_interrupt = 0xAU;  // drives the WWD event
inline constexpr std::uint32_t window_100_percent = 0x5U;  // a feed is always in window
inline constexpr std::uint32_t key_first = 0xE51AU;
inline constexpr std::uint32_t key_second = 0xA35CU;
inline constexpr std::uint32_t preload_max = 0xFFFU;
inline constexpr unsigned preload_shift = 13U;

// ESM (SDK cslr_esm.h, esm v1).
inline constexpr std::uintptr_t esm_en = 0x08U;
inline constexpr std::uintptr_t esm_hi = 0x2CU;            // high-priority groups pending
inline constexpr std::uintptr_t esm_pin_ctrl = 0x40U;
inline constexpr std::uintptr_t esm_pin_sts = 0x44U;
inline constexpr std::uint32_t esm_enable_key = 0xFU;
inline constexpr std::uint32_t esm_pin_clear = 0x5U;       // a CLEAR event, then normal
inline constexpr std::uint32_t esm_pin_deasserted = 1U;    // error_pin_n high

[[nodiscard]] constexpr std::uintptr_t esm_group(const Instance& at, const std::uintptr_t offset) noexcept
{
    return at.esm + 0x400U + (at.esm_event / 32U) * 0x20U + offset;
}

// The RTI's registers sit in its functional-clock domain: TI's driver waits
// 25 us between the set-up writes.
inline void settle() noexcept
{
    const std::uint64_t until = hal::time::now_us() + 25U;

    while (hal::time::now_us() < until)
    {
    }
}

} // namespace detail

// Restart the countdown.
inline void feed(const Instance& at) noexcept
{
    detail::reg(at.rti + detail::wdkey) = detail::key_first;
    detail::reg(at.rti + detail::wdkey) = detail::key_second;
}

// Arm the watchdog for about wanted_us on an RTI clocked at clock_hz;
// returns the timeout applied, in microseconds.
[[nodiscard]] inline hal::Result<std::uint32_t> arm(const Instance& at, const std::uint64_t clock_hz, const std::uint64_t wanted_us) noexcept
{
    using namespace detail;
    using hal::Error;

    if (reg(at.rti + dwdctrl) == dwd_enable)
    {
        // Already running (armed by someone else): its preload can no longer
        // be changed, so the timeout would be unknown.
        return std::unexpected(Error::access_denied);
    }

    const std::uint64_t ticks = (clock_hz * wanted_us / 1'000'000U) >> preload_shift;

    if (clock_hz == 0U || ticks == 0U || ticks - 1U > preload_max)
    {
        return std::unexpected(Error::unavailable);
    }

    const auto preload = static_cast<std::uint32_t>(ticks - 1U);
    const std::uint32_t event_bit = 1U << (at.esm_event % 32U);

    // The error path first: clear any old ESM state, then arm the reset only
    // if nothing is pending.
    reg(esm_group(at, 0x04U)) = event_bit;                                 // STS, W1C (raw too)
    reg(at.esm + esm_pin_ctrl) = esm_pin_clear;
    reg(esm_group(at, 0x10U)) = reg(esm_group(at, 0x10U)) | event_bit;     // INT_PRIO: high
    reg(esm_group(at, 0x08U)) = event_bit;                                 // INTR_EN_SET
    reg(esm_group(at, 0x14U)) = event_bit;                                 // PIN_EN_SET
    reg(at.esm + esm_en) = esm_enable_key;

    if ((reg(at.esm + esm_pin_sts) & 1U) != esm_pin_deasserted || reg(at.esm + esm_hi) != 0U)
    {
        return std::unexpected(Error::faulted);
    }

    reg(at.kick0) = 0x68EF'3490U;
    reg(at.kick0 + 4U) = 0xD172'BC5AU;
    // Read-modify-write: the low bits read back as their "no reset" values.
    reg(at.rst_ctrl) = reg(at.rst_ctrl) & ~at.esm_reset_bit;

    if ((reg(at.rst_ctrl) & at.esm_reset_bit) != 0U)
    {
        return std::unexpected(Error::access_denied);
    }

    // The watchdog, as TI's Watchdog_open (watchdog_rti.c, v1).
    reg(at.rti + wdstatus) = wdstatus_clear;
    reg(at.rti + wwdsizectrl) = window_100_percent;
    reg(at.rti + dwdprld) = preload;
    settle();
    reg(at.rti + wwdrxnctrl) = reaction_interrupt;
    settle();
    reg(at.rti + gctrl) = reg(at.rti + gctrl) & ~gctrl_cos;
    settle();
    reg(at.rti + dwdctrl) = dwd_enable;
    settle();

    if (reg(at.rti + dwdctrl) != dwd_enable)
    {
        return std::unexpected(Error::faulted);
    }

    feed(at);
    const std::uint64_t timeout_ticks = static_cast<std::uint64_t>(preload + 1U) << preload_shift;
    return static_cast<std::uint32_t>(timeout_ticks * 1'000'000U / clock_hz);
}

} // namespace rti_watchdog
