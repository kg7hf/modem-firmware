/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Start-up for the M4F (am64x_m4f.ld): the vector table at local 0, the
// reset handler, and the fault report.
//
// R5FSS0-0 copies the image into IRAM (with .data in place), points the
// RAT at MSRAM and the SoC's peripherals, and releases the core
// (r5f/m4f_start.cpp).  The core starts from the vector table at local 0:
// the main stack's top and m4f_reset.  SVC, PendSV and SysTick go straight
// to the FreeRTOS port; a fault, or an interrupt nothing claimed, is
// written to the hand-off block for the R5F to print, and the core stops.

#include <cstdint>

#include "m4f_handoff.hpp"

extern "C"
{
extern std::uint32_t __main_stack_top;
extern std::uint32_t __bss_start__;
extern std::uint32_t __bss_end__;
extern std::uint32_t __msram_bss_start__;
extern std::uint32_t __msram_bss_end__;
extern std::uint32_t __usb_dma_start__;
extern std::uint32_t __usb_dma_end__;
extern void (*__init_array_start[])();
extern void (*__init_array_end[])();

void vPortSVCHandler();
void xPortPendSVHandler();
void xPortSysTickHandler();

[[noreturn]] void m4f_reset() noexcept;
void m4f_fault() noexcept;

// Peripheral handlers: a platform file defines the real one; otherwise the
// interrupt is reported as a fault.
void m4f_mcu_uart0_irq() noexcept __attribute__((weak, alias("m4f_fault"))); // pc_link_uart.cpp
}

namespace
{

constexpr unsigned interrupts = 64U; // MCU_M4FSS0_CORE0_NVIC_IN_0..63

volatile std::uint32_t& reg(const std::uintptr_t address) noexcept
{
    return *reinterpret_cast<volatile std::uint32_t*>(address);
}

constexpr std::uintptr_t scb_cpacr = 0xE000'ED88U;
constexpr std::uintptr_t scb_cfsr = 0xE000'ED28U;

void zero(std::uint32_t* from, const std::uint32_t* const to) noexcept
{
    while (from < to)
    {
        *from++ = 0U;
    }
}

} // namespace

// The faulting PC from the exception frame, the fault status, then stop.
extern "C" [[noreturn]] void m4f_fault_report(const std::uint32_t* const frame) noexcept
{
    m4f_handoff::Block& block = m4f_handoff::block();
    block.fault_pc = frame[6];
    block.fault_cfsr = reg(scb_cfsr);
    asm volatile("dsb" : : : "memory");
    block.state = m4f_handoff::fault;

    for (;;)
    {
        asm volatile("wfi");
    }
}

// The frame is on whichever stack was in use.
extern "C" __attribute__((naked)) void m4f_fault() noexcept
{
    asm volatile("tst   lr, #4          \n"
                 "ite   eq              \n"
                 "mrseq r0, msp         \n"
                 "mrsne r0, psp         \n"
                 "b     m4f_fault_report\n");
}

using Handler = void (*)();

struct VectorTable
{
    const void* stack_top;
    Handler handlers[15U + interrupts];
};

namespace
{

constexpr VectorTable make_vectors() noexcept
{
    VectorTable table{&__main_stack_top, {}};

    for (Handler& handler : table.handlers)
    {
        handler = &m4f_fault;
    }

    table.handlers[0] = &m4f_reset;           // 1  reset
    table.handlers[10] = vPortSVCHandler;                         // 11 SVC
    table.handlers[13] = xPortPendSVHandler;                      // 14 PendSV
    table.handlers[14] = xPortSysTickHandler;                     // 15 SysTick
    table.handlers[15U + 24U] = &m4f_mcu_uart0_irq;              // 40 NVIC_IN_24: MCU_UART0
    return table;
}

} // namespace

__attribute__((section(".vectors"), used)) constinit const VectorTable m4f_vectors = make_vectors();

extern "C" [[noreturn]] void m4f_reset() noexcept
{
    reg(scb_cpacr) = reg(scb_cpacr) | (0xFU << 20U); // CP10, CP11: the FPU
    asm volatile("dsb\n isb" : : : "memory");

    zero(&__bss_start__, &__bss_end__);
    zero(&__msram_bss_start__, &__msram_bss_end__);
    zero(&__usb_dma_start__, &__usb_dma_end__);

    for (auto* constructor = __init_array_start; constructor < __init_array_end; ++constructor)
    {
        (*constructor)();
    }

    asm volatile("bl main" : : : "memory"); // C++ may not call main() itself

    for (;;)
    {
        asm volatile("wfi");
    }
}
