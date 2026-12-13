/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// hal for the i.MX RT1176 Cortex-M4: a secondary core the M7 starts
// (cm7/m4_start.c).
//
// The M4's console is the log ring in the boot hand-off block (m4_log.c),
// which the M7 prints with an "[M4] " prefix. Its state, heartbeat, the
// chip's unique ID and the boot ID are hand-off fields too
// (include/m4_handoff.h). Time is GPT1, which the M7 started
// (src/time_gpt.cpp); the watchdog is WDOG2 (src/watchdog_wdog.cpp);
// storage is the SD card (common/src/storage_sd.cpp, src/sd_host_usdhc.c).

#include "hal/console.hpp"
#include "hal/cores.hpp"
#include "hal/system.hpp"

#include <cstdarg>
#include <cstdint>
#include <string_view>

#include "board.hpp"

extern "C"
{
#include "chip.h"
#include "m4_handoff.h"
#include "m4_log.h"
#include "memory_map.h"
}

namespace
{

M4Handoff_t& handoff() noexcept
{
    return *reinterpret_cast<M4Handoff_t*>(mmSHARED_M4);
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
    board::init_led();
}

void print_banner(const std::string_view title) noexcept
{
    vM4LogWrite(title.data(), static_cast<std::uint32_t>(title.size()));
    vM4LogPrintf(" on i.MX RT1176 Cortex-M4, %u Hz, image %s %s\r\n", static_cast<unsigned>(SystemCoreClock), __DATE__, __TIME__);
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
    const M4Handoff_t& block = handoff();
    const std::uint64_t id = (static_cast<std::uint64_t>(block.boot_id[1]) << 32U) | block.boot_id[0];
    return (id != 0U) ? id : 1U;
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
