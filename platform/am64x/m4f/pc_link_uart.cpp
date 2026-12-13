/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The PC link (link/pc_link.hpp) on the SK-AM64: MCU_UART0, the CP2105's
// Enhanced port on J11 (COM15 on the bench PC), owned by the M4F.
//
// The transport reset.  The ALE1 wire protocol's reset line is the PC's DTR
// (the CDC link on the DK1 and EVK), but the SK wires only RTS and CTS
// between the CP2105 and MCU_UART0.  So here the PC's RTS, which the SoC
// reads as CTS, takes DTR's part: asserted holds the stream open
// (connected), deasserted is a transport reset (the rings and FIFOs are
// dropped and the generation moves on).  The PC side must drive RTS as it
// drives DTR.
//
// 115200 8N1, as modem-terminal's serial transport opens the port.  The
// SoC's RTS is held asserted (the PC may always send); the receive ring
// absorbs bursts.  Receive and transmit are interrupt driven (MCU_UART0 is
// the M4F's NVIC input 24) into two byte rings; read() and write() copy
// with interrupts masked, so the handler can drop both rings on a reset.
//
// Pads: MCU_PADCONFIG10-13 (RXD, TXD, CTSn, RTSn), mode 0; TI's bootloader
// leaves them in GPIO mode.  The UART's clock rate comes from the R5F
// (TI-SCI) in the hand-off block.  Addresses are the M4F's (RAT).

#include "pc_link_uart.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "hal/console.hpp"
#include "link/pc_link.hpp"
#include "m4f_handoff.hpp"
#include "m4f_registers.hpp"

namespace
{

using m4f::reg;
using m4f::soc;

// Pads (MCU PADCFG_CTRL0: pads at 0x04084000, lock partition 1 kicked at
// 0x04085008).
constexpr std::uintptr_t pad_kick = soc(0x0408'5008U);
constexpr std::uintptr_t pad_rxd = soc(0x0408'4028U);  // MCU_PADCONFIG10, ball A9
constexpr std::uintptr_t pad_txd = soc(0x0408'402CU);  // MCU_PADCONFIG11, ball A8
constexpr std::uintptr_t pad_ctsn = soc(0x0408'4030U); // MCU_PADCONFIG12, ball D8
constexpr std::uintptr_t pad_rtsn = soc(0x0408'4034U); // MCU_PADCONFIG13, ball E8
constexpr std::uint32_t pad_schmitt = 1U << 14U;
constexpr std::uint32_t pad_pull_disable = 1U << 16U;
constexpr std::uint32_t pad_pull_up = 1U << 17U;
constexpr std::uint32_t pad_input = 1U << 18U;
constexpr std::uint32_t pad_in = pad_schmitt | pad_input | pad_pull_up; // mode 0
constexpr std::uint32_t pad_out = pad_schmitt | pad_pull_disable;       // mode 0

// MCU_UART0 (the TRM's UART registers; the same IP as MAIN_UART0).
constexpr std::uintptr_t uart = soc(0x04A0'0000U);
constexpr std::uintptr_t thr = uart + 0x00U;  // RHR on read; DLL with LCR[7]
constexpr std::uintptr_t ier = uart + 0x04U;  // DLH with LCR[7]
constexpr std::uintptr_t iir_fcr = uart + 0x08U;
constexpr std::uintptr_t lcr = uart + 0x0CU;
constexpr std::uintptr_t mcr = uart + 0x10U;
constexpr std::uintptr_t lsr = uart + 0x14U;
constexpr std::uintptr_t msr = uart + 0x18U;
constexpr std::uintptr_t mdr1 = uart + 0x20U;
constexpr std::uintptr_t ssr = uart + 0x44U;
constexpr std::uintptr_t sysc = uart + 0x54U;
constexpr std::uintptr_t syss = uart + 0x58U;

constexpr std::uint32_t ier_rx = 1U << 0U;
constexpr std::uint32_t ier_tx = 1U << 1U;
constexpr std::uint32_t ier_line = 1U << 2U;
constexpr std::uint32_t ier_modem = 1U << 3U;
constexpr std::uint32_t fcr_enable_clear = 0x07U; // FIFOs on, both cleared
constexpr std::uint32_t lcr_8n1 = 0x03U;
constexpr std::uint32_t lcr_divisor = 0x80U;
constexpr std::uint32_t mcr_rts = 1U << 1U;       // drives RTSn low: the PC may send
constexpr std::uint32_t lsr_rx_data = 1U << 0U;
constexpr std::uint32_t msr_cts = 1U << 4U;       // CTSn low: the PC's RTS asserted
constexpr std::uint32_t ssr_tx_full = 1U << 0U;
constexpr std::uint32_t mdr1_disable = 7U;
constexpr std::uint32_t mdr1_uart16x = 0U;
constexpr std::uint32_t baud = 115'200U;

constexpr unsigned nvic_irq = 24U; // MCU_UART0_USART_IRQ_0
constexpr std::uintptr_t nvic_iser0 = 0xE000'E100U;
constexpr std::uintptr_t nvic_ipr = 0xE000'E400U;
constexpr std::uint8_t irq_priority = 0xC0U; // below the kernel's mask (0xA0): no FreeRTOS calls in it

constexpr std::size_t ring_bytes = 4096U; // each way; a power of two

struct Ring
{
    std::array<std::uint8_t, ring_bytes> bytes{};
    std::uint32_t head = 0; // bytes ever put
    std::uint32_t tail = 0; // bytes ever taken

    [[nodiscard]] std::uint32_t used() const noexcept { return head - tail; }
    void clear() noexcept { tail = head; }
};

// In MSRAM with the other large buffers (am64x_m4f.ld): the DRAM is full.
__attribute__((section(".bss.msram.pc_link_rx"))) Ring rx_ring;
__attribute__((section(".bss.msram.pc_link_tx"))) Ring tx_ring;
volatile std::uint32_t generation = 1U; // never zero
volatile bool cts = false;
std::uint32_t rx_dropped = 0;
std::uint32_t line_errors = 0;

std::uint32_t mask() noexcept
{
    std::uint32_t primask = 0U;
    asm volatile("mrs %0, primask\n cpsid i" : "=r"(primask) : : "memory");
    return primask;
}

void unmask(const std::uint32_t primask) noexcept
{
    asm volatile("msr primask, %0" : : "r"(primask) : "memory");
}

// In the handler: drop both directions and start a new generation.
void transport_reset() noexcept
{
    rx_ring.clear();
    tx_ring.clear();
    reg(iir_fcr) = fcr_enable_clear;
    reg(ier) = reg(ier) & ~ier_tx;
    generation = (generation + 1U == 0U) ? 1U : generation + 1U;
}

void update_cts() noexcept
{
    const bool now = (reg(msr) & msr_cts) != 0U; // reading MSR clears its change bits

    if (cts && !now)
    {
        transport_reset();
    }

    cts = now;
}

void fill_tx_fifo() noexcept
{
    while (tx_ring.used() != 0U && (reg(ssr) & ssr_tx_full) == 0U)
    {
        reg(thr) = tx_ring.bytes[tx_ring.tail % ring_bytes];
        ++tx_ring.tail;
    }

    if (tx_ring.used() == 0U)
    {
        reg(ier) = reg(ier) & ~ier_tx;
    }
}

bool link_connected() noexcept
{
    return cts;
}

std::uint32_t link_generation() noexcept
{
    return generation;
}

std::size_t link_read(const std::span<std::uint8_t> buffer) noexcept
{
    const std::uint32_t primask = mask();
    std::size_t count = 0;

    while (count < buffer.size() && rx_ring.used() != 0U)
    {
        buffer[count++] = rx_ring.bytes[rx_ring.tail % ring_bytes];
        ++rx_ring.tail;
    }

    unmask(primask);
    return count;
}

std::size_t link_write(const std::uint32_t for_generation, const std::span<const std::uint8_t> bytes) noexcept
{
    const std::uint32_t primask = mask();
    std::size_t count = 0;

    if (for_generation == generation && cts)
    {
        while (count < bytes.size() && tx_ring.used() < ring_bytes)
        {
            tx_ring.bytes[tx_ring.head % ring_bytes] = bytes[count++];
            ++tx_ring.head;
        }

        if (count != 0U)
        {
            reg(ier) = reg(ier) | ier_tx; // the handler fills the FIFO
        }
    }

    unmask(primask);
    return count;
}

constexpr pc_link::Link uart_link{link_connected, link_generation, link_read, link_write};

} // namespace

extern "C" void m4f_mcu_uart0_irq() noexcept
{
    for (;;)
    {
        const std::uint32_t iir = reg(iir_fcr);

        if ((iir & 1U) != 0U) // nothing pending
        {
            return;
        }

        switch ((iir >> 1U) & 0x1FU)
        {
        case 0x00U: // modem status
            update_cts();
            break;

        case 0x01U: // transmit holding register empty
            fill_tx_fifo();
            break;

        case 0x03U: // receiver line status: an error; the LSR read below clears it
            ++line_errors;
            [[fallthrough]];

        default: // receive data, receive timeout
            while ((reg(lsr) & lsr_rx_data) != 0U)
            {
                const auto byte = static_cast<std::uint8_t>(reg(thr));

                if (rx_ring.used() < ring_bytes)
                {
                    rx_ring.bytes[rx_ring.head % ring_bytes] = byte;
                    ++rx_ring.head;
                }
                else
                {
                    ++rx_dropped;
                }
            }

            break;
        }
    }
}

namespace pc_link_uart
{

void start() noexcept
{
    const std::uint32_t clock_hz = m4f_handoff::block().uart_hz;

    if (clock_hz == 0U)
    {
        return; // the R5F could not power the UART: no PC link
    }

    m4f::unlock_partition(pad_kick);
    reg(pad_rxd) = pad_in;
    reg(pad_ctsn) = pad_in;
    reg(pad_txd) = pad_out;
    reg(pad_rtsn) = pad_out;

    reg(sysc) = reg(sysc) | 2U; // soft reset

    while ((reg(syss) & 1U) == 0U)
    {
    }

    const std::uint32_t divisor = (clock_hz + 8U * baud) / (16U * baud);
    reg(mdr1) = mdr1_disable;
    reg(lcr) = lcr_divisor;
    reg(thr) = divisor & 0xFFU;
    reg(ier) = (divisor >> 8U) & 0xFFU;
    reg(lcr) = lcr_8n1;
    reg(iir_fcr) = fcr_enable_clear;
    reg(mcr) = mcr_rts;
    reg(mdr1) = mdr1_uart16x;

    cts = (reg(msr) & msr_cts) != 0U;
    reg(ier) = ier_rx | ier_line | ier_modem;

    reinterpret_cast<volatile std::uint8_t*>(nvic_ipr)[nvic_irq] = irq_priority;
    reg(nvic_iser0) = 1U << nvic_irq;

    pc_link::attach(uart_link);
    hal::console::print("  PC link MCU_UART0 (J11), %u baud from %u Hz (divisor %u), PC's RTS %s\r\n", static_cast<unsigned>(baud),
                        static_cast<unsigned>(clock_hz), static_cast<unsigned>(divisor), cts ? "asserted" : "not asserted");
}

Counters counters() noexcept
{
    return {rx_dropped, line_errors};
}

} // namespace pc_link_uart
