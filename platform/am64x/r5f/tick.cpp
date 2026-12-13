/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The FreeRTOS tick on R5FSS0-0: DMTimer8, as TI's own FreeRTOS port uses
// it (SDK ClockP for this core): 25 MHz from HFOSC0, auto-reload, its
// overflow interrupt on VIM input 160, level, lowest priority.
// FreeRTOSConfig.h names these as configSETUP_TICK_INTERRUPT and
// configCLEAR_TICK_INTERRUPT.

#include <cstdint>

#include "FreeRTOS.h"

#include "registers.hpp"
#include "ti_sci.hpp"
#include "vim.hpp"

extern "C" void FreeRTOS_Tick_Handler(void);

namespace
{

using selftest::reg;

constexpr std::uint32_t timer8_device = 44U;               // TISCI_DEV_TIMER8
constexpr std::uintptr_t timer8_clock_mux = 0x4300'81D0U;  // CTRL_MMR0 TIMER8_CLKSEL: 0 = HFOSC0
constexpr std::uintptr_t ctrl_mmr_lock2_kick0 = 0x4300'9008U;
constexpr std::uint32_t timer_input_hz = 25'000'000U;

constexpr std::uintptr_t timer8 = 0x0248'0000U;
constexpr std::uintptr_t irqstatus = timer8 + 0x28U;       // write 1 to clear
constexpr std::uintptr_t irqenable_set = timer8 + 0x2CU;
constexpr std::uintptr_t tclr = timer8 + 0x38U;            // [0] start, [1] auto-reload
constexpr std::uintptr_t tcrr = timer8 + 0x3CU;
constexpr std::uintptr_t tldr = timer8 + 0x40U;
constexpr std::uint32_t overflow = 1U << 1U;

constexpr std::uint32_t tick_interrupt = 160U;             // R5FSS0_CORE0_INTR_IN_160: TIMER8
constexpr std::uint32_t lowest_priority = 15U;

void tick_isr() noexcept
{
    FreeRTOS_Tick_Handler(); // clears the timer through configCLEAR_TICK_INTERRUPT
}

} // namespace

extern "C" void vConfigureTickInterrupt(void)
{
    static_cast<void>(ti_sci::set_device(timer8_device, ti_sci::DeviceState::on));
    selftest::unlock_partition(ctrl_mmr_lock2_kick0);
    reg(timer8_clock_mux) = 0U;

    const std::uint32_t cycles = timer_input_hz / configTICK_RATE_HZ;
    const std::uint32_t count = 0xFFFF'FFFFU - (cycles - 1U);
    reg(tclr) = 0U;
    reg(irqstatus) = overflow;
    reg(tcrr) = count;
    reg(tldr) = count;
    reg(irqenable_set) = overflow;
    vim::attach(tick_interrupt, lowest_priority, vim::Trigger::level, tick_isr);
    reg(tclr) = (1U << 1U) | (1U << 0U);
}

extern "C" void vClearTickInterrupt(void)
{
    reg(irqstatus) = overflow;
}
