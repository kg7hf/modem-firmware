/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// hal::time on the i.MX RT1176, either core: GPT1 counting microseconds.
//
// The M7 sets GPT1 up at start-up (gpt_start(): 24 MHz / 24, free-running);
// both cores read the same counter, so their times compare.  The counter is
// 32 bits (it wraps every 71.6 minutes): each core extends it to 64 bits,
// which holds as long as the core reads it at least once per wrap (the
// os-frameworks watchdog task reads it many times a second).

#include "hal/time.hpp"

#include <cstdint>

#include "gpt_time.hpp"

extern "C"
{
#include "chip.h"
}

namespace
{

constexpr std::uint32_t gpt1_clock_root = 14; // CCM clock root index
constexpr std::uint32_t gpt1_clock_gate = 64; // CCM LPCG index
constexpr std::uint32_t gpt_clock_source_peripheral = 1;
constexpr std::uint32_t root_clock_hz = 24'000'000;
constexpr std::uint32_t counter_hz = 1'000'000;

std::uint32_t last_count = 0;
std::uint64_t upper = 0;

} // namespace

namespace platform
{

void gpt_start() noexcept
{
    // Clock root: mux 0 (OSC_RC_48M_DIV2, 24 MHz), divide by 1, gate on.
    CCM->CLOCK_ROOT[gpt1_clock_root].CONTROL = CCM_CLOCK_ROOT_CONTROL_MUX(0U) | CCM_CLOCK_ROOT_CONTROL_DIV(0U);
    CCM->LPCG[gpt1_clock_gate].DIRECT = CCM_LPCG_DIRECT_ON(1U);

    GPT1->CR = 0U;
    GPT1->CR = GPT_CR_SWR_MASK;

    while ((GPT1->CR & GPT_CR_SWR_MASK) != 0U)
    {
    }

    GPT1->PR = GPT_PR_PRESCALER((root_clock_hz / counter_hz) - 1U);
    GPT1->CR = GPT_CR_CLKSRC(gpt_clock_source_peripheral) | GPT_CR_FRR_MASK | GPT_CR_ENMOD_MASK | GPT_CR_EN_MASK;
}

} // namespace platform

namespace hal::time
{

std::uint64_t now_us() noexcept
{
    // The extension is shared by every caller on this core, interrupts
    // included: update it with interrupts masked.
    const std::uint32_t mask = __get_PRIMASK();
    __disable_irq();

    const std::uint32_t count = GPT1->CNT;

    if (count < last_count)
    {
        upper += 1ULL << 32U;
    }

    last_count = count;
    const std::uint64_t now = upper | count;
    __set_PRIMASK(mask);
    return now;
}

} // namespace hal::time
