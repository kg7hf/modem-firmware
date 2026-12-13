/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The hal (common/include/hal) on the AM64x M4F: a secondary core that
// R5FSS0-0 starts (r5f/m4f_start.cpp).
//
//   console    the log ring in the hand-off block (include/m4f_handoff.hpp),
//              which the R5F prints with an "[M4] " prefix
//   time       the GTC, through the RAT (its rate from the hand-off block)
//   system     the clock, the chip's identity and the boot ID from the
//              hand-off block; init() attaches the PC link on MCU_UART0
//              (pc_link_uart.cpp)
//   cores      state and heartbeat in the hand-off block
//   cache      nothing to do: the M4F has no cache
//   watchdog   MCU_RTI0 through MCU_ESM0 (watchdog_mcu_rti.cpp)
//   led        none: LD11 is the boot core's run light (r5f/hal_r5f.cpp)
//   storage    the board's EEPROM on I2C0 (storage_eeprom.cpp)

#include <array>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "FreeRTOS.h"
#include "console_format.hpp"
#include "hal/cache.hpp"
#include "hal/console.hpp"
#include "hal/cores.hpp"
#include "hal/led.hpp"
#include "hal/system.hpp"
#include "hal/time.hpp"
#include "m4f_handoff.hpp"
#include "m4f_registers.hpp"
#include "pc_link_uart.hpp"

extern "C"
{
std::uint32_t SystemCoreClock = 400'000'000U; // FreeRTOSConfig's configCPU_CLOCK_HZ; init() sets it

// The FreeRTOS heap (configAPPLICATION_ALLOCATED_HEAP) in MSRAM, beside the
// other large buffers, so the M4F's 64 KiB DRAM keeps the stacks and .bss.
__attribute__((section(".bss.msram.heap"))) std::uint8_t ucHeap[configTOTAL_HEAP_SIZE];
}

namespace
{

using m4f::reg;

constexpr std::uintptr_t gtc_cntcv_lo = m4f::soc(0x00A9'0008U);
constexpr std::uintptr_t gtc_cntcv_hi = m4f::soc(0x00A9'000CU);

std::uint64_t gtc_hz = 225'000'000U;

[[nodiscard]] std::uint64_t gtc_count() noexcept
{
    std::uint32_t high = reg(gtc_cntcv_hi);
    std::uint32_t low = reg(gtc_cntcv_lo);

    while (high != reg(gtc_cntcv_hi)) // the low word wrapped between the reads
    {
        high = reg(gtc_cntcv_hi);
        low = reg(gtc_cntcv_lo);
    }

    return (static_cast<std::uint64_t>(high) << 32U) | low;
}

// Into the ring with interrupts masked, so lines from different tasks and
// interrupts do not interleave; dropped and counted when the ring is full.
void ring_write(const char* const text, const std::size_t length) noexcept
{
    m4f_handoff::Block& block = m4f_handoff::block();
    std::uint32_t primask = 0U;
    asm volatile("mrs %0, primask\n cpsid i" : "=r"(primask) : : "memory");

    const std::uint32_t head = block.log_head;

    if ((head - block.log_tail) + length > m4f_handoff::log_size)
    {
        block.log_dropped = block.log_dropped + static_cast<std::uint32_t>(length);
    }
    else
    {
        for (std::size_t i = 0; i < length; ++i)
        {
            block.log[(head + i) & (m4f_handoff::log_size - 1U)] = text[i];
        }

        asm volatile("dmb" : : : "memory"); // the bytes before the index the R5F reads
        block.log_head = head + static_cast<std::uint32_t>(length);
    }

    asm volatile("msr primask, %0" : : "r"(primask) : "memory");
}

} // namespace

namespace hal::console
{

void write(const std::string_view text) noexcept
{
    ring_write(text.data(), text.size());
}

void vprint(const char* const format, std::va_list arguments) noexcept
{
    std::array<char, 160> buffer{};
    const std::size_t length = console_format::format(buffer, format, arguments);
    ring_write(buffer.data(), length);
}

void print(const char* const format, ...) noexcept
{
    std::va_list arguments;
    va_start(arguments, format);
    vprint(format, arguments);
    va_end(arguments);
}

} // namespace hal::console

namespace hal::system
{

void init() noexcept
{
    const m4f_handoff::Block& block = m4f_handoff::block();

    if (block.core_hz != 0U)
    {
        SystemCoreClock = block.core_hz;
    }

    if (block.gtc_hz != 0U)
    {
        gtc_hz = block.gtc_hz;
    }

    pc_link_uart::start();
}

void print_banner(const std::string_view title) noexcept
{
    console::write("\r\n");
    console::write(title);
    console::print("\r\n  CPU     M4F (MCU_M4FSS0), CPUID 0x%08x, %u MHz\r\n", static_cast<unsigned>(reg(0xE000'ED00U)),
                   static_cast<unsigned>(SystemCoreClock / 1'000'000U));
}

std::uint32_t core_clock_hz() noexcept
{
    return SystemCoreClock;
}

UniqueId unique_id() noexcept
{
    const m4f_handoff::Block& block = m4f_handoff::block();
    return {block.unique_id[0], block.unique_id[1], block.unique_id[2]};
}

std::uint64_t boot_id() noexcept
{
    const m4f_handoff::Block& block = m4f_handoff::block();
    const std::uint64_t id = (static_cast<std::uint64_t>(block.boot_id[1]) << 32U) | block.boot_id[0];
    return (id != 0U) ? id : 1U;
}

ResetCause reset_cause() noexcept
{
    return ResetCause::other; // the boot core reports it
}

} // namespace hal::system

namespace hal::time
{

std::uint64_t now_us() noexcept
{
    const std::uint64_t ticks = gtc_count();
    return (ticks / gtc_hz) * 1'000'000U + (ticks % gtc_hz) * 1'000'000U / gtc_hz;
}

} // namespace hal::time

namespace hal::cache
{

void clean(const void* /*address*/, std::size_t /*bytes*/) noexcept
{
    asm volatile("dsb" : : : "memory"); // no cache: only order the writes
}

} // namespace hal::cache

namespace hal::cores
{

void report_state(const State state) noexcept
{
    m4f_handoff::block().state = (state == State::started) ? m4f_handoff::started : m4f_handoff::scheduler;
}

void heartbeat() noexcept
{
    m4f_handoff::Block& block = m4f_handoff::block();
    block.heartbeat = block.heartbeat + 1U;
}

} // namespace hal::cores

namespace hal::led
{

void set(const bool /*on*/) noexcept
{
}

void toggle() noexcept
{
}

} // namespace hal::led
