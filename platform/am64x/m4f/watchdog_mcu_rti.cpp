/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// hal::watchdog on the M4F: MCU_RTI0, the MCU domain's RTI for the M4F,
// whose expiry MCU_ESM0 (event 85) turns into a device warm reset (MCU
// CTRL_MMR RST_CTRL bit 17, MCU_ESM_ERROR_RST_EN_Z): the whole chip
// restarts from the ROM.  How and why: include/rti_watchdog.hpp.
//
// The M4F has no TI-SCI of its own here: R5FSS0-0 powers MCU_RTI0 and
// passes its clock's rate in the hand-off block (r5f/m4f_start.cpp).  All
// addresses are the M4F's, through its RAT (m4f_registers.hpp).

#include "hal/watchdog.hpp"

#include <cstdint>

#include "m4f_handoff.hpp"
#include "m4f_registers.hpp"
#include "rti_watchdog.hpp"

namespace
{

constexpr rti_watchdog::Instance mcu_rti0{
    .rti = m4f::soc(0x0488'0000U),
    .esm = m4f::soc(0x0410'0000U),          // MCU_ESM0
    .esm_event = 85U,                       // MCU_ESM0_ESM_PLS_EVENT0_MCU_RTI0_INTR_WWD_0
    .rst_ctrl = m4f::soc(0x0451'8170U),     // MCU CTRL_MMR0 RST_CTRL
    .kick0 = m4f::soc(0x0451'9008U),        // its partition 6
    .esm_reset_bit = 1U << 17U,             // MCU_ESM_ERROR_RST_EN_Z
};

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

    const std::uint32_t clock_hz = m4f_handoff::block().rti_hz;

    if (clock_hz == 0U)
    {
        return std::unexpected(Error::unavailable);
    }

    const auto armed = rti_watchdog::arm(mcu_rti0, clock_hz, 1'000'000U);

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
    rti_watchdog::feed(mcu_rti0);
}

} // namespace hal::watchdog
