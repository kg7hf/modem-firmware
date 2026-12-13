/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// hal::watchdog on R5FSS0-0: its own RTI, RTI8 (TRM "RTI8 is dedicated to
// the first R5F CPU core in the Main domain"), whose expiry ESM0 (event
// 162) turns into a MAIN warm reset (MAIN CTRL_MMR RST_CTRL bit 17).  The
// ROM then boots again from the boot switches, and MCU_CTRL_MMR0 RST_SRC
// bit 30 (MAIN_ESM_ERROR) records the cause (hal_r5f.cpp).  How and why:
// include/rti_watchdog.hpp.
//
// The RTI's clock is whatever TI's firmware reports for it (HFOSC0, 25 MHz,
// unless something changed the mux): 1 s is a preload of 3051, and the
// 12-bit preload reaches 1.34 s.

#include "hal/watchdog.hpp"

#include <cstdint>

#include "rti_watchdog.hpp"
#include "ti_sci.hpp"

namespace
{

constexpr rti_watchdog::Instance rti8{
    .rti = 0x0E08'0000U,
    .esm = 0x0042'0000U,          // ESM0
    .esm_event = 162U,            // ESM0_ESM_PLS_EVENT0_RTI8_INTR_WWD_0
    .rst_ctrl = 0x4301'8170U,     // MAIN CTRL_MMR0 RST_CTRL
    .kick0 = 0x4301'9008U,        // its partition 6
    .esm_reset_bit = 1U << 17U,   // MAIN_ESM_ERROR_RST_EN_Z
};

constexpr ti_sci::ClockId rti8_clock{127U, 0U}; // TISCI_DEV_RTI8, RTI_CLK

std::uint32_t timeout_microseconds = 0U;
bool started = false;

} // namespace

namespace hal::watchdog
{

Result<void> start() noexcept
{
    if (started)
    {
        return {};
    }

    if (!ti_sci::set_device(rti8_clock.device, ti_sci::DeviceState::on))
    {
        return std::unexpected(Error::unavailable);
    }

    const auto clock_hz = ti_sci::get_freq(rti8_clock);

    if (!clock_hz)
    {
        return std::unexpected(Error::unavailable);
    }

    const auto armed = rti_watchdog::arm(rti8, *clock_hz, 1'000'000U);

    if (!armed)
    {
        return std::unexpected(armed.error());
    }

    timeout_microseconds = *armed;
    started = true;
    return {};
}

bool running() noexcept
{
    return started;
}

std::uint32_t timeout_us() noexcept
{
    return timeout_microseconds;
}

void feed() noexcept
{
    rti_watchdog::feed(rti8);
}

} // namespace hal::watchdog
