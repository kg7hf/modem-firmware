/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// hal for the STM32MP15 Cortex-A7, core 0: the boot core.
//
// Thin bindings onto the existing C drivers (console.c, board.c,
// clock_stm32mp1xx.c, m4_control.c).  The M4 image is the one stage 1 left
// in the DDR (m4_image.h), from the card's m4 partition or put there by the
// debugger.
//
// Time: the generic timer's physical count (STGEN, 24 MHz), which the M4
// reads too (STGENR).  Watchdog: IWDG1 (the secure independent watchdog, on
// the 32 kHz LSI), frozen while this core is halted by a debugger.

#include "hal/cache.hpp"
#include "hal/console.hpp"
#include "hal/cores.hpp"
#include "hal/system.hpp"
#include "hal/time.hpp"
#include "hal/watchdog.hpp"

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

extern "C"
{
#include "board.h"
#include "clock.h"
#include "console.h"
#include "console_lock.h"
#include "m4_control.h"
#include "m4_image.h"
}

namespace
{

constexpr std::string_view chip_and_core = " on STM32MP157 Cortex-A7";

hal::Error to_error(const std::int32_t m4_error) noexcept
{
    switch (m4_error)
    {
    case m4ERR_ETZPC_LOCKED:
        return hal::Error::access_denied;
    case m4ERR_COPY:
        return hal::Error::copy_failed;
    case m4ERR_NO_START:
        return hal::Error::timeout;
    case m4ERR_USB_SUPPLY:
    case m4ERR_USB_REGULATOR:
        return hal::Error::supply_failed;
    case m4ERR_FAULT:
        return hal::Error::faulted;
    default:
        return hal::Error::unavailable;
    }
}

// The M4 image's two parts, as stage 1 left them at m4imgSTAGING.
struct M4Parts
{
    std::span<const std::uint8_t> retram;
    std::span<const std::uint8_t> sram2;
};

std::uint32_t get32(const std::span<const std::uint8_t> bytes, const std::size_t offset) noexcept
{
    return static_cast<std::uint32_t>(bytes[offset]) | (static_cast<std::uint32_t>(bytes[offset + 1U]) << 8U) | (static_cast<std::uint32_t>(bytes[offset + 2U]) << 16U) |
           (static_cast<std::uint32_t>(bytes[offset + 3U]) << 24U);
}

// zlib's CRC-32, bit by bit: the M4 image (under 200 KB) takes a few ms.
std::uint32_t crc32(const std::span<const std::uint8_t> bytes) noexcept
{
    std::uint32_t crc = ~0U;

    for (const std::uint8_t byte : bytes)
    {
        crc ^= byte;

        for (unsigned bit = 0U; bit < 8U; ++bit)
        {
            crc = (crc >> 1U) ^ (0xEDB88320U & (0U - (crc & 1U)));
        }
    }

    return ~crc;
}

// Checks the header and both CRCs again: the DDR keeps whatever an earlier
// boot left there, and stage 1 clears the header only when the card has no
// good image.  Prints why when there is no image to start.
std::optional<M4Parts> staged_m4_image() noexcept
{
    const std::span<const std::uint8_t> staging{reinterpret_cast<const std::uint8_t*>(m4imgSTAGING), m4imgSTAGING_BYTES};
    const std::span<const std::uint8_t> header = staging.first(m4imgHEADER_BYTES);
    const std::uint32_t magic = get32(header, 0U);
    const std::uint32_t retram_bytes = get32(header, 8U);
    const std::uint32_t sram2_bytes = get32(header, 12U);
    const std::uint32_t image_bytes = get32(header, 16U);

    if ((magic != m4imgMAGIC) || (get32(header, 4U) != m4imgVERSION))
    {
        vConsolePrintf("  M4      no image in the DDR (magic 0x%08x)\r\n", static_cast<unsigned>(magic));
        return std::nullopt;
    }

    if ((crc32(header.first(28U)) != get32(header, 28U)) || (retram_bytes == 0U) || (retram_bytes > m4imgRETRAM_MAX) || (sram2_bytes > m4imgSRAM2_MAX) ||
        (image_bytes != (retram_bytes + sram2_bytes)))
    {
        vConsolePrintf("  M4      image header in the DDR is not valid\r\n");
        return std::nullopt;
    }

    const std::span<const std::uint8_t> image = staging.subspan(m4imgHEADER_BYTES, image_bytes);

    if (crc32(image) != get32(header, 20U))
    {
        vConsolePrintf("  M4      image in the DDR fails its CRC\r\n");
        return std::nullopt;
    }

    return M4Parts{image.first(retram_bytes), image.subspan(retram_bytes)};
}

// IWDG keys and set-up: the LSI (32 kHz nominal) divided by 32 counts about
// once a millisecond, so the reload value is the timeout in milliseconds.
constexpr std::uint32_t iwdg_key_enable = 0xCCCCU;
constexpr std::uint32_t iwdg_key_write = 0x5555U;
constexpr std::uint32_t iwdg_key_reload = 0xAAAAU;
constexpr std::uint32_t iwdg_prescaler_div32 = 3U;
constexpr std::uint32_t watchdog_timeout_ms = 2000U;
constexpr std::uint64_t register_update_bound_us = 50'000U; // a few LSI cycles in practice

bool watchdog_started = false;

// The debug freeze registers are in the debug clock domain.
void enable_debug_registers() noexcept
{
    RCC->DBGCFGR |= RCC_DBGCFGR_DBGCKEN;
}

bool wait_until(const std::uint64_t bound_us, bool (*const condition)()) noexcept
{
    const std::uint64_t start = hal::time::now_us();

    while (!condition())
    {
        if ((hal::time::now_us() - start) > bound_us)
        {
            return false;
        }
    }

    return true;
}

// The M4's watchdog (WWDG1, on its APB1) is the M4's to start and feed; the
// A7 sets its debug freeze, since DBGMCU is the A7's to configure.  (lM4Start
// clocks WWDG1 just before it releases the M4: the clock is off while the M4
// is held, so a held M4's watchdog cannot expire.)
void prepare_m4_watchdog() noexcept
{
    enable_debug_registers();
    DBGMCU->APB1FZ2 |= DBGMCU_APB1_FZ_DBG_WWDG1_STOP;
}

} // namespace

namespace hal::cache
{

// DCCMVAC, line by line, to the point of coherency: through L1 and the
// cluster's L2, so the M4 (which does not snoop them) reads DDR as written.
void clean(const void* const address, const std::size_t bytes) noexcept
{
    constexpr std::uintptr_t line = 64U; // the Cortex-A7's data cache line
    const auto start = reinterpret_cast<std::uintptr_t>(address) & ~(line - 1U);
    const auto end = reinterpret_cast<std::uintptr_t>(address) + bytes;

    for (std::uintptr_t at = start; at < end; at += line)
    {
        __asm volatile("mcr p15, 0, %0, c7, c10, 1" : : "r"(at) : "memory");
    }

    __asm volatile("dsb" : : : "memory");
}

} // namespace hal::cache

namespace hal::console
{

void write(const std::string_view text) noexcept
{
    const std::uint32_t taken = ulConsoleLock();

    for (const char character : text)
    {
        vConsolePutChar(character);
    }

    vConsoleUnlock(taken);
}

void print(const char* const format, ...) noexcept
{
    std::va_list arguments;
    va_start(arguments, format);
    vConsoleVPrintf(format, arguments);
    va_end(arguments);
}

void vprint(const char* const format, std::va_list arguments) noexcept
{
    vConsoleVPrintf(format, arguments);
}

} // namespace hal::console

namespace hal::system
{

void init() noexcept
{
    // The console runs from the HSI, so it works before and after the clock
    // switch and can report a failure of it.
    vBoardInit();
    vConsoleLockInit(); // used once the scheduler runs

    // Stop an M4 and USB DMA left running by an earlier image before the
    // clocks change: reprogramming the PLLs under them wedged the A7.
    vM4StopAndQuiesceUSB();
    static_cast<void>(SystemClock_Config());
}

void print_banner(const std::string_view title) noexcept
{
    std::array<char, 80> line{};
    const std::size_t title_length = std::min(title.size(), line.size() - chip_and_core.size() - 1U);
    auto end = std::copy_n(title.begin(), title_length, line.begin());
    std::copy(chip_and_core.begin(), chip_and_core.end(), end);
    vBoardPrintInfo(line.data());
}

std::uint32_t core_clock_hz() noexcept
{
    return SystemCoreClock;
}

ResetCause reset_cause() noexcept
{
    const std::uint32_t flags = RCC->MP_RSTSCLRR;
    RCC->MP_RSTSCLRR = flags; // write 1 to clear: the next boot sees only its own cause

    // A power-on also sets the pad flag, so the order matters.
    if ((flags & (RCC_MP_RSTSCLRR_IWDG1RSTF | RCC_MP_RSTSCLRR_IWDG2RSTF)) != 0U)
    {
        return ResetCause::watchdog;
    }

    if ((flags & (RCC_MP_RSTSCLRR_PORRSTF | RCC_MP_RSTSCLRR_BORRSTF)) != 0U)
    {
        return ResetCause::power_on;
    }

    if ((flags & RCC_MP_RSTSCLRR_PADRSTF) != 0U)
    {
        return ResetCause::reset_pin;
    }

    if ((flags & (RCC_MP_RSTSCLRR_MPSYSRSTF | RCC_MP_RSTSCLRR_MCSYSRSTF)) != 0U)
    {
        return ResetCause::software;
    }

    return ResetCause::other;
}

} // namespace hal::system

namespace hal::time
{

std::uint64_t now_us() noexcept
{
    // CNTFRQ holds the counter rate (24 MHz from the HSE on the DK boards).
    const std::uint32_t ticks_per_us = __get_CNTFRQ() / 1'000'000U;
    return __get_CNTPCT() / ((ticks_per_us != 0U) ? ticks_per_us : 24U);
}

} // namespace hal::time

namespace hal::watchdog
{

Result<void> start() noexcept
{
    RCC->RDLSICR |= RCC_RDLSICR_LSION;

    if (!wait_until(register_update_bound_us, [] { return (RCC->RDLSICR & RCC_RDLSICR_LSIRDY) != 0U; }))
    {
        return std::unexpected(Error::timeout);
    }

    RCC->MP_APB5ENSETR = RCC_MP_APB5ENSETR_IWDG1APBEN;
    enable_debug_registers();
    DBGMCU->APB5FZ1 |= DBGMCU_APB5_FZ_DBG_IWDG1_STOP;

    IWDG1->KR = iwdg_key_enable;
    IWDG1->KR = iwdg_key_write;
    IWDG1->PR = iwdg_prescaler_div32;
    IWDG1->RLR = watchdog_timeout_ms;

    if (!wait_until(register_update_bound_us, [] { return IWDG1->SR == 0U; }))
    {
        return std::unexpected(Error::timeout);
    }

    IWDG1->KR = iwdg_key_reload;
    watchdog_started = true;
    return {};
}

bool running() noexcept
{
    return watchdog_started;
}

std::uint32_t timeout_us() noexcept
{
    return watchdog_timeout_ms * 1000U;
}

void feed() noexcept
{
    IWDG1->KR = iwdg_key_reload;
}

} // namespace hal::watchdog

namespace hal::cores
{

Result<void> start_secondaries() noexcept
{
    // The M4 runs the USB stacks, but the A7 owns the PHY, its supplies and
    // the security settings, so it prepares them first.  The M4 still starts
    // if the PHY did not come up; it then leaves USB off.
    const bool phy_ready = lUSBPhyPrepareForOTG() == 0;
    prepare_m4_watchdog();
    const std::optional<M4Parts> parts = staged_m4_image();

    if (!parts)
    {
        return std::unexpected(hal::Error::unavailable);
    }

    const std::span<const std::uint8_t> image = parts->retram;
    const std::span<const std::uint8_t> sram2_image = parts->sram2;
    const auto length = static_cast<std::uint32_t>(image.size());
    const auto sram2_length = static_cast<std::uint32_t>(sram2_image.size());
    const std::int32_t result = lM4Start(image.data(), length, sram2_image.data(), sram2_length, phy_ready ? 1U : 0U);

    vConsolePrintf("  M4      image %u bytes in RETRAM, %u in SRAM2, start %s (%d)\r\n", static_cast<unsigned>(length), static_cast<unsigned>(sram2_length), (result == 0) ? "ok" : "FAILED",
                   static_cast<int>(result));

    if (result != 0)
    {
        return std::unexpected(to_error(result));
    }

    return {};
}

void poll() noexcept
{
    vM4LogPump();
}

} // namespace hal::cores
