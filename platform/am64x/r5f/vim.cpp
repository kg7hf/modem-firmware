/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The VIM dispatch (vim.hpp).  Registers: TI's HwiP_armv7r_vim.h (MCU+ SDK).

#include "vim.hpp"

#include <array>

#include "registers.hpp"

namespace vim
{

namespace
{

using selftest::reg;

constexpr std::uintptr_t base = 0x2FFF'0000U;              // this core's VIM
constexpr std::uintptr_t irqvec = base + 0x18U;            // write the number: end of interrupt
constexpr std::uintptr_t actirq = base + 0x20U;            // [31] valid, [9:0] the active IRQ

constexpr std::uintptr_t group(const std::uint32_t n) noexcept
{
    return base + 0x400U + ((n >> 5U) & 0xFU) * 0x20U;
}

constexpr std::uintptr_t sts(const std::uint32_t n) noexcept { return group(n) + 0x04U; }      // write 1 to clear
constexpr std::uintptr_t int_en(const std::uint32_t n) noexcept { return group(n) + 0x08U; }   // write 1 to enable
constexpr std::uintptr_t int_dis(const std::uint32_t n) noexcept { return group(n) + 0x0CU; }  // write 1 to disable
constexpr std::uintptr_t int_map(const std::uint32_t n) noexcept { return group(n) + 0x18U; }  // 0 IRQ, 1 FIQ
constexpr std::uintptr_t int_type(const std::uint32_t n) noexcept { return group(n) + 0x1CU; } // 0 level, 1 pulse
constexpr std::uintptr_t int_pri(const std::uint32_t n) noexcept { return base + 0x1000U + n * 4U; }

constexpr std::uint32_t interrupts = 512U;

struct Entry
{
    Handler handler;
    bool pulse;
};

std::array<Entry, interrupts> table{};

[[nodiscard]] constexpr std::uint32_t bit(const std::uint32_t n) noexcept
{
    return 1U << (n & 0x1FU);
}

} // namespace

// TI's bootloader runs on this core first and may leave its interrupts
// enabled in the VIM (its own tick is DMTimer8 too): disable and clear
// every one before the first attach.
void reset_once() noexcept
{
    static bool done = false;

    if (done)
    {
        return;
    }

    for (std::uint32_t n = 0; n < interrupts; n += 32U)
    {
        reg(int_dis(n)) = 0xFFFF'FFFFU;
        reg(sts(n)) = 0xFFFF'FFFFU;
    }

    done = true;
}

void attach(const std::uint32_t number, const std::uint32_t priority, const Trigger trigger, const Handler handler) noexcept
{
    if (number >= interrupts)
    {
        return;
    }

    reset_once();

    reg(int_dis(number)) = bit(number);
    table[number] = {handler, trigger == Trigger::pulse};
    reg(int_map(number)) = reg(int_map(number)) & ~bit(number);
    reg(int_type(number)) = trigger == Trigger::pulse ? (reg(int_type(number)) | bit(number)) : (reg(int_type(number)) & ~bit(number));
    reg(int_pri(number)) = priority & 0xFU;
    reg(sts(number)) = bit(number);
    reg(int_en(number)) = bit(number);
}

} // namespace vim

// The port's end-of-interrupt write (configEOI_ADDRESS) lands here: the
// VIM is acknowledged in the handler below, where the number is known.
extern "C"
{
volatile std::uint32_t r5f_eoi_sink = 0U;
}

// Called by the port's IRQ entry (FreeRTOS_IRQ_Handler, through its weak
// vApplicationIRQHandler, which saves the FPU registers first).
extern "C" void vApplicationFPUSafeIRQHandler(std::uint32_t /*unused*/) noexcept
{
    using selftest::reg;

    // Reading IRQVEC acknowledges the interrupt (puts it in service); the
    // write at the end ends it.  Without the read the VIM stops presenting
    // interrupts after a few (TI's HwiP_irq_handler_c does the same).
    [[maybe_unused]] const std::uint32_t vector = reg(vim::irqvec);
    const std::uint32_t active = reg(vim::actirq);

    if ((active & (1U << 31U)) == 0U)
    {
        reg(vim::irqvec) = 0U; // spurious: end it all the same
        return;
    }

    const std::uint32_t number = active & 0x3FFU;

    if (number < vim::interrupts)
    {
        const vim::Entry& entry = vim::table[number];

        if (entry.pulse)
        {
            reg(vim::sts(number)) = vim::bit(number); // a pulse is cleared before the handler
        }

        if (entry.handler != nullptr)
        {
            entry.handler();
        }

        if (!entry.pulse)
        {
            reg(vim::sts(number)) = vim::bit(number); // a level, once its source is quiet
        }
    }

    reg(vim::irqvec) = number;
}
