/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// hal::watchdog on the i.MX RT1176: WDOG1 for the M7, WDOG2 for the M4.
//
// WDOG counts down in half seconds from its 32 kHz clock; this sets 1 s.  WDBG
// suspends it while the core is halted by a debugger.  Its power-down counter
// (a forced reset 16 s after reset) is switched off in SystemInit() on the M7,
// for both WDOGs, whether or not a watchdog is started.

#include "hal/watchdog.hpp"

#include <cstdint>

extern "C"
{
#include "chip.h"
}

namespace
{

#if defined(CPU_MIMXRT1176DVMAA_cm7)
WDOG_Type* const wdog = WDOG1;
constexpr std::uint32_t wdog_clock_gate = 14; // CCM LPCG index, WDOG1
#else
WDOG_Type* const wdog = WDOG2;
constexpr std::uint32_t wdog_clock_gate = 15; // CCM LPCG index, WDOG2
#endif

constexpr std::uint32_t timeout_half_seconds = 2; // 1 s
constexpr std::uint16_t service_first = 0x5555U;
constexpr std::uint16_t service_second = 0xAAAAU;

bool started = false;

} // namespace

namespace hal::watchdog
{

Result<void> start() noexcept
{
    CCM->LPCG[wdog_clock_gate].DIRECT = CCM_LPCG_DIRECT_ON(1U);

    // WT: timeout = (WT + 1) x 0.5 s.  WDA and SRS high: no forced assertion,
    // no software reset.  WDE last: once set it cannot be cleared.
    wdog->WCR = static_cast<std::uint16_t>(WDOG_WCR_WT(timeout_half_seconds - 1U) | WDOG_WCR_WDA_MASK | WDOG_WCR_SRS_MASK | WDOG_WCR_WDBG_MASK);
    wdog->WCR = static_cast<std::uint16_t>(wdog->WCR | WDOG_WCR_WDE_MASK);
    started = true;
    return {};
}

bool running() noexcept
{
    return started;
}

std::uint32_t timeout_us() noexcept
{
    return timeout_half_seconds * 500'000U;
}

void feed() noexcept
{
    wdog->WSR = service_first;
    wdog->WSR = service_second;
}

} // namespace hal::watchdog
