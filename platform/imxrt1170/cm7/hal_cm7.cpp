/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// hal for the i.MX RT1176 Cortex-M7: the boot core.
//
// Console: LPUART1 (on the EVK, the debug probe's USB serial port), polled,
// 115200 8N1, clocked from the 48 MHz RC oscillator / 2 so it works with
// whatever clock tree the boot ROM left.  The board routes its pins.
//
// SDRAM: the EVK's 64 MB at 0x80000000 (sdram_semc.c), set up by init()
// before any role runs, and reported in the banner.  Not tested on hardware
// yet.
//
// The M4: start_secondaries() starts it (m4_start.c) and waits until it has
// reached main(); poll() prints its log ring with an "[M4] " prefix and
// reports a fault it took (include/m4_handoff.h).

#include "hal/cache.hpp"
#include "hal/console.hpp"
#include "hal/cores.hpp"
#include "hal/system.hpp"
#include "hal/time.hpp"

#include <array>
#include <cstdarg>
#include <cstdint>
#include <string_view>

#include "board.hpp"
#include "console_format.hpp"
#include "gpt_time.hpp"

extern "C"
{
#include "chip.h"
#include "m4_handoff.h"
#include "memory_map.h"

bool xSdramInit(void);
bool xM4ImageFits(std::uint32_t* itcm_bytes, std::uint32_t* ocram_bytes);
void vM4Clock(void);
void vM4Load(const std::uint32_t chip_uid[3], std::uint64_t boot_id);
void vM4Release(void);
}

namespace
{

constexpr std::uint32_t lpuart1_clock_root = 25; // CCM clock root index
constexpr std::uint32_t lpuart1_clock_gate = 86; // CCM LPCG index
constexpr std::uint32_t console_clock_hz = 24'000'000;
constexpr std::uint32_t console_baud = 115'200;
constexpr std::uint32_t oversampling = 16;
constexpr std::uint32_t baud_divider = (console_clock_hz + (oversampling * console_baud / 2U)) / (oversampling * console_baud);

constexpr std::size_t line_max = 160;

bool sdram_ready = false;

constexpr std::uint32_t cache_line = 32U;
constexpr std::uint64_t m4_start_timeout_us = 1'000'000U;

M4Handoff_t& handoff() noexcept
{
    return *reinterpret_cast<M4Handoff_t*>(mmSHARED_M7);
}

// The chip's 64-bit unique ID (fuse words 16 and 17).
void read_chip_uid(std::uint32_t (&uid)[3]) noexcept
{
    uid[0] = OCOTP->FUSEN[16].FUSE;
    uid[1] = OCOTP->FUSEN[17].FUSE;
    uid[2] = 0U;
}

// A value new at each start: the cycles since reset (SystemInit starts the
// counter before the regulator and PLL waits, whose lengths vary), mixed
// with the time and the chip ID (splitmix64).
std::uint64_t make_boot_id(const std::uint32_t (&uid)[3]) noexcept
{
    std::uint64_t value = (static_cast<std::uint64_t>(DWT->CYCCNT) << 32U) ^ hal::time::now_us() ^ (static_cast<std::uint64_t>(uid[1]) << 32U) ^ uid[0];
    value += 0x9E37'79B9'7F4A'7C15ULL;
    value = (value ^ (value >> 30U)) * 0xBF58'476D'1CE4'E5B9ULL;
    value = (value ^ (value >> 27U)) * 0x94D0'49BB'1331'11EBULL;
    value ^= value >> 31U;
    return (value != 0U) ? value : 1U;
}

void console_init() noexcept
{
    // Mux 0 (OSC_RC_48M_DIV2, 24 MHz), divide by 1, clock gate on.
    CCM->CLOCK_ROOT[lpuart1_clock_root].CONTROL = CCM_CLOCK_ROOT_CONTROL_MUX(0U) | CCM_CLOCK_ROOT_CONTROL_DIV(0U);
    CCM->LPCG[lpuart1_clock_gate].DIRECT = CCM_LPCG_DIRECT_ON(1U);

    board::configure_console_pins();

    LPUART1->GLOBAL = LPUART_GLOBAL_RST_MASK;
    LPUART1->GLOBAL = 0U;
    LPUART1->BAUD = LPUART_BAUD_OSR(oversampling - 1U) | LPUART_BAUD_SBR(baud_divider);
    LPUART1->CTRL = LPUART_CTRL_TE_MASK | LPUART_CTRL_RE_MASK;
}

void put_char(const char character) noexcept
{
    while ((LPUART1->STAT & LPUART_STAT_TDRE_MASK) == 0U)
    {
    }

    LPUART1->DATA = static_cast<std::uint8_t>(character);
}

} // namespace

namespace hal::console
{

void write(const std::string_view text) noexcept
{
    for (const char character : text)
    {
        put_char(character);
    }
}

void vprint(const char* const format, std::va_list arguments) noexcept
{
    std::array<char, line_max> line{};
    const std::size_t length = console_format::format(line, format, arguments);
    write(std::string_view(line.data(), length));
}

void print(const char* const format, ...) noexcept
{
    std::va_list arguments;
    va_start(arguments, format);
    vprint(format, arguments);
    va_end(arguments);
}

} // namespace hal::console

namespace hal::cache
{

// The M7's data cache is write-back for flash and SDRAM (cm7/mpu_cm7.c):
// clean the lines that cover the range.
void clean(const void* const address, const std::size_t bytes) noexcept
{
    if (bytes == 0U)
    {
        return;
    }

    const auto start = reinterpret_cast<std::uintptr_t>(address) & ~static_cast<std::uintptr_t>(cache_line - 1U);
    const auto end = reinterpret_cast<std::uintptr_t>(address) + bytes;
    SCB_CleanDCache_by_Addr(reinterpret_cast<std::uint32_t*>(start), static_cast<std::int32_t>(end - start));
}

} // namespace hal::cache

namespace hal::system
{

void init() noexcept
{
    console_init();
    platform::gpt_start(); // hal::time, for both cores
    board::init_led();
    sdram_ready = xSdramInit();
}

void print_banner(const std::string_view title) noexcept
{
    console::write("\r\n");
    console::write(title);
    console::print(" on i.MX RT1176 Cortex-M7, %u Hz\r\n", static_cast<unsigned>(SystemCoreClock));
    console::write(sdram_ready ? "  SDRAM   64 MB at 0x80000000\r\n" : "  SDRAM   FAILED to start: external RAM unusable\r\n");
}

std::uint32_t core_clock_hz() noexcept
{
    return SystemCoreClock;
}

ResetCause reset_cause() noexcept
{
    const std::uint32_t flags = SRC->SRSR;
    SRC->SRSR = flags; // write 1 to clear: the next boot sees only its own cause

    if ((flags & (SRC_SRSR_WDOG_RST_B_M7_MASK | SRC_SRSR_WDOG3_RST_B_M7_MASK | SRC_SRSR_WDOG4_RST_B_M7_MASK)) != 0U)
    {
        return ResetCause::watchdog;
    }

    if ((flags & SRC_SRSR_IPP_RESET_B_M7_MASK) != 0U)
    {
        return ResetCause::power_on;
    }

    if ((flags & SRC_SRSR_IPP_USER_RESET_B_M7_MASK) != 0U)
    {
        return ResetCause::reset_pin;
    }

    if ((flags & (SRC_SRSR_M7_REQUEST_M7_MASK | SRC_SRSR_JTAG_SW_RST_M7_MASK)) != 0U)
    {
        return ResetCause::software;
    }

    return ResetCause::other;
}

} // namespace hal::system

namespace hal::cores
{

Result<void> start_secondaries() noexcept
{
    std::uint32_t uid[3];
    read_chip_uid(uid);
    std::uint32_t itcm_bytes = 0U;
    std::uint32_t ocram_bytes = 0U;

    if (!xM4ImageFits(&itcm_bytes, &ocram_bytes))
    {
        console::print("  M4      image too large (%u bytes for the TCM, %u for OCRAM): not started\r\n", static_cast<unsigned>(itcm_bytes),
                       static_cast<unsigned>(ocram_bytes));
        return std::unexpected(Error::unavailable);
    }

    vM4Clock();
    vM4Load(uid, make_boot_id(uid));
    vM4Release();

    // Until it reaches main(), bounded; then poll() takes over its log.
    const std::uint64_t started = time::now_us();
    const M4Handoff_t& block = handoff();

    while (block.m4_state == m4hoSTATE_RESET && time::now_us() - started < m4_start_timeout_us)
    {
    }

    const bool running = block.m4_state != m4hoSTATE_RESET && block.m4_state != m4hoSTATE_FAULT;
    const char* const outcome = running ? "started" : (block.m4_state == m4hoSTATE_FAULT ? "FAULTED" : "no answer");
    console::print("  M4      image %u bytes in its TCM, %u in OCRAM, at %u Hz: %s\r\n", static_cast<unsigned>(itcm_bytes), static_cast<unsigned>(ocram_bytes),
                   static_cast<unsigned>(block.mcu_hz), outcome);

    if (!running)
    {
        return std::unexpected(Error::unavailable);
    }

    return {};
}

// The M4's log, "[M4] " at each line's start; a line not finished yet is
// continued next time.
void poll() noexcept
{
    static bool at_line_start = true;
    static std::uint32_t reported_state = m4hoSTATE_RESET;
    M4Handoff_t& block = handoff();

    if (block.magic != m4hoMAGIC)
    {
        return;
    }

    const std::uint32_t head = block.log_head;
    __DMB();
    std::uint32_t tail = block.log_tail;

    while (tail != head)
    {
        if (at_line_start)
        {
            console::write("[M4] ");
        }

        const char character = block.log[tail & (m4hoLOG_SIZE - 1U)];
        put_char(character);
        at_line_start = character == '\n';
        ++tail;
    }

    __DMB();
    block.log_tail = tail;

    if (block.m4_state == m4hoSTATE_FAULT && reported_state != m4hoSTATE_FAULT)
    {
        console::print("\r\n[M4] *** fault: PC 0x%08x CFSR 0x%08x ***\r\n", static_cast<unsigned>(block.m4_fault_pc), static_cast<unsigned>(block.m4_fault_cfsr));
    }

    reported_state = block.m4_state;
}

} // namespace hal::cores
