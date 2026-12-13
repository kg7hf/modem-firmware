/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// hal for the STM32MP15 Cortex-M4: a secondary core started by the A7.
//
// The M4 has no UART of its own: its console is the log ring in the boot
// hand-off block (m4_log.c), which the A7 prints.  Its state, heartbeat and
// the chip's unique ID are hand-off fields too (platform/stm32mp15/include/
// m4_handoff.h).
//
// Time: the A7's system counter (STGEN), read through its read-only view
// (STGENR), so both cores share one clock.  Watchdog: WWDG1, the M4's own,
// clocked from the MCU APB1; the A7 clocks it and sets its debug freeze.

#include "hal/console.hpp"
#include "hal/cores.hpp"
#include "hal/system.hpp"
#include "hal/time.hpp"
#include "hal/watchdog.hpp"

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdint>
#include <string_view>

extern "C"
{
#include "m4_handoff.h"
#include "m4_log.h"
#include "memory_map.h"
#include "stm32mp1xx.h"
}

namespace
{

constexpr std::string_view banner_prefix = "M4 ";
constexpr std::string_view chip_and_core = " on Cortex-M4, ";

M4Handoff_t& handoff() noexcept
{
    // The block's address is fixed by the memory map; the A7 fills it before
    // it releases the M4.
    return *reinterpret_cast<M4Handoff_t*>(mmSHARED_M4);
}

// WWDG1: the counter runs down from 0x7F and resets at 0x3F, 64 steps of
// 4096 x 2^WDGTB APB1 clocks.  The slowest base (WDGTB = 7) gives the longest
// timeout, about 320 ms at the DK1's 104 MHz APB1.  The window is left fully
// open (W = 0x7F), so a feed is never too early.
constexpr std::uint32_t wwdg_counter_top = 0x7FU;
constexpr std::uint32_t wwdg_steps = 64U;
constexpr std::uint32_t wwdg_time_base = 7U;
constexpr std::uint64_t wwdg_clocks_per_step = 4096ULL << wwdg_time_base;

bool watchdog_started = false;

std::uint32_t apb1_hz() noexcept
{
    const std::uint32_t divider_log2 = (RCC->APB1DIVR & RCC_APB1DIVR_APB1DIV) >> RCC_APB1DIVR_APB1DIV_Pos;
    return SystemCoreClock >> std::min<std::uint32_t>(divider_log2, 4U);
}

} // namespace

namespace hal::console
{

void write(const std::string_view text) noexcept
{
    vM4LogWrite(text.data(), static_cast<std::uint32_t>(text.size()));
}

void print(const char* const format, ...) noexcept
{
    std::va_list arguments;
    va_start(arguments, format);
    vM4LogVPrintf(format, arguments);
    va_end(arguments);
}

void vprint(const char* const format, std::va_list arguments) noexcept
{
    vM4LogVPrintf(format, arguments);
}

} // namespace hal::console

namespace hal::system
{

void init() noexcept
{
    // SystemInit() (start-up code) has already set the FPU, VTOR and the
    // clock rate from the hand-off block; nothing else to bring up here.
}

void print_banner(const std::string_view title) noexcept
{
    std::array<char, 64> line{};
    const std::size_t title_length = std::min(title.size(), line.size() - banner_prefix.size() - chip_and_core.size() - 1U);
    auto end = std::copy(banner_prefix.begin(), banner_prefix.end(), line.begin());
    end = std::copy_n(title.begin(), title_length, end);
    std::copy(chip_and_core.begin(), chip_and_core.end(), end);
    vM4LogPrintf("%s%u Hz, image %s %s\r\n", line.data(), static_cast<unsigned>(SystemCoreClock), __DATE__, __TIME__);
}

std::uint32_t core_clock_hz() noexcept
{
    return SystemCoreClock;
}

UniqueId unique_id() noexcept
{
    const M4Handoff_t& block = handoff();
    return {block.chip_uid[0], block.chip_uid[1], block.chip_uid[2]};
}

std::uint64_t boot_id() noexcept
{
    // RNG2, clocked by the A7 before it starts the M4 (m4_control.c).  Two
    // 32-bit words; if the generator reports an error or stays silent, the
    // system counter and the chip ID still give a value unlikely to repeat.
    static std::uint64_t id = 0;

    if (id != 0U)
    {
        return id;
    }

    RNG2->CR = RNG_CR_RNGEN;
    std::uint64_t value = 0;
    std::uint32_t words = 0;

    for (std::uint32_t tries = 0; tries < 100'000U && words < 2U; ++tries)
    {
        const std::uint32_t status = RNG2->SR;

        if ((status & (RNG_SR_SECS | RNG_SR_CECS)) != 0U)
        {
            break;
        }

        if ((status & RNG_SR_DRDY) != 0U)
        {
            value = (value << 32U) | RNG2->DR;
            ++words;
        }
    }

    if (words < 2U)
    {
        const UniqueId uid = unique_id();
        value ^= hal::time::now_us() ^ (static_cast<std::uint64_t>(uid[0]) << 32U) ^ uid[1] ^ uid[2];
    }

    id = (value != 0U) ? value : 1U;
    return id;
}

} // namespace hal::system

namespace hal::cores
{

void report_state(const State state) noexcept
{
    handoff().m4_state = (state == State::started) ? m4hoSTATE_STARTED : m4hoSTATE_SCHEDULER;
}

void heartbeat() noexcept
{
    M4Handoff_t& block = handoff();
    block.m4_heartbeat = block.m4_heartbeat + 1U;
}

} // namespace hal::cores

namespace hal::time
{

std::uint64_t now_us() noexcept
{
    // A coherent 64-bit read of two 32-bit halves: retry if the upper half
    // moved while the lower one was read.
    std::uint32_t upper = STGENR->CNTCVU;
    std::uint32_t lower = STGENR->CNTCVL;

    while (STGENR->CNTCVU != upper)
    {
        upper = STGENR->CNTCVU;
        lower = STGENR->CNTCVL;
    }

    const std::uint64_t count = (static_cast<std::uint64_t>(upper) << 32U) | lower;
    const std::uint32_t ticks_per_us = handoff().stgen_hz / 1'000'000U; // the A7's CNTFRQ
    return count / ((ticks_per_us != 0U) ? ticks_per_us : 24U);
}

} // namespace hal::time

namespace hal::watchdog
{

Result<void> start() noexcept
{
    WWDG1->CFR = (wwdg_time_base << WWDG_CFR_WDGTB_Pos) | WWDG_CFR_W;
    WWDG1->CR = WWDG_CR_WDGA | wwdg_counter_top;
    watchdog_started = true;
    return {};
}

bool running() noexcept
{
    return watchdog_started;
}

std::uint32_t timeout_us() noexcept
{
    return static_cast<std::uint32_t>((wwdg_clocks_per_step * wwdg_steps * 1'000'000ULL) / apb1_hz());
}

void feed() noexcept
{
    WWDG1->CR = WWDG_CR_WDGA | wwdg_counter_top;
}

} // namespace hal::watchdog
