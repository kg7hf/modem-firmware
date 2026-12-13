/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// hal::cores on R5FSS0-0, the boot core: it starts the M4F and relays its
// log, as the DK1's A7 and the EVK's M7 do for their M4s.
//
// The M4F's image travels inside this one (m4f_image.S: m4f_iram.bin, the
// M4F's IRAM part, made from m4f.elf by platform.cmake).  The sequence is
// TI's bootloader's (SDK bootloader_soc.c), as the self-test proved it
// (boot/am64x/selftest/cores.cpp): own the core, power it with its reset
// held, zero both RAMs (their ECC needs every word written once), copy the
// image, set the RAT, release the reset, hand the core back.
//
// The RAT gives the M4F the SoC (m4f/m4f_registers.hpp): MSRAM and the first
// 256 MiB of DDR 1:1, so the shared areas (links.cpp, the hand-off block) and
// the rendered transmit audio in DDR have one address on both cores; local
// 0xA0000000 and 0xC0000000 onto SoC 0x0 and 0x20000000, 512 MiB each, for
// the peripherals.  (TI's SDK maps local 0x80000000 onto SoC 0x0 instead,
// which left DDR out of the M4F's reach.)

#include <cstddef>
#include <cstdint>

#include "hal/console.hpp"
#include "hal/cores.hpp"
#include "hal/system.hpp"
#include "hal/time.hpp"
#include "m4f_handoff.hpp"
#include "registers.hpp"
#include "ti_sci.hpp"

extern "C" const std::uint8_t m4f_iram_image[];
extern "C" const std::uint8_t m4f_iram_image_end[];

namespace
{

using selftest::reg;

// The M4F's RAMs and RAT as the R5F sees them.
constexpr std::uintptr_t m4f_iram = 0x0500'0000U;
constexpr std::uint32_t m4f_iram_bytes = 192U * 1024U;
constexpr std::uintptr_t m4f_dram = 0x0504'0000U;
constexpr std::uint32_t m4f_dram_bytes = 64U * 1024U;
constexpr std::uintptr_t m4f_rat = 0x05FF'0000U;
constexpr std::uint32_t rat_enable = 1U << 31U;

constexpr std::uint32_t m4f_device = 9U;                  // TISCI_DEV_MCU_M4FSS0_CORE0
constexpr ti_sci::ClockId mcu_rti0_clock{132U, 0U};       // TISCI_DEV_MCU_RTI0, RTI_CLK
constexpr ti_sci::ClockId mcu_uart0_clock{149U, 0U};      // TISCI_DEV_MCU_UART0, FCLK_CLK
constexpr ti_sci::ClockId i2c0_clock{102U, 0U};           // TISCI_DEV_I2C0, CLK: the settings EEPROM (m4f/storage_eeprom.cpp)
constexpr std::uint32_t usb0_device = 161U;               // TISCI_DEV_USB0: the radio's USB host (m4f/usb0_host.cpp)
constexpr std::uint64_t start_timeout_us = 2'000'000U;

struct RatRegion
{
    std::uint32_t local;
    std::uint32_t soc;
    std::uint32_t log2_bytes;
};

constexpr RatRegion rat_regions[] = {
    {0x7000'0000U, 0x7000'0000U, 21U}, // MSRAM, 2 MiB
    {0x8000'0000U, 0x8000'0000U, 28U}, // DDR, the R5F's 256 MiB (am64x_r5f0_0.ld)
    {0xA000'0000U, 0x0000'0000U, 29U}, // MAIN and MCU peripherals (m4f::soc)
    {0xC000'0000U, 0x2000'0000U, 29U},
};

void fill(const std::uintptr_t address, const std::uint32_t bytes) noexcept
{
    for (std::uint32_t offset = 0; offset < bytes; offset += 4U)
    {
        reg(address + offset) = 0U;
    }
}

void copy(const std::uintptr_t to, const std::uint8_t* const from, const std::size_t bytes) noexcept
{
    for (std::size_t offset = 0; offset < bytes; offset += 4U)
    {
        std::uint32_t word = 0U;

        for (std::size_t i = 0; i < 4U && offset + i < bytes; ++i)
        {
            word |= static_cast<std::uint32_t>(from[offset + i]) << (8U * i);
        }

        reg(to + offset) = word;
    }
}

void set_rat() noexcept
{
    for (std::uint32_t j = 0; j < sizeof(rat_regions) / sizeof(rat_regions[0]); ++j)
    {
        const RatRegion& region = rat_regions[j];
        const std::uintptr_t ctrl = m4f_rat + 0x20U + 16U * j;
        reg(ctrl) = 0U;
        reg(ctrl + 0x4U) = region.local;  // BASE
        reg(ctrl + 0x8U) = region.soc;    // TRANS_L
        reg(ctrl + 0xCU) = 0U;            // TRANS_U
        reg(ctrl) = rat_enable | region.log2_bytes;
    }
}

struct Clocks
{
    std::uint32_t core_hz;
    std::uint32_t rti_hz;
    std::uint32_t uart_hz;
    bool usb_powered;
    std::uint32_t i2c_hz;
};

// A device the M4F uses, powered on; its functional clock's rate, or 0.
std::uint32_t power(const ti_sci::ClockId clock) noexcept
{
    if (!ti_sci::set_device(clock.device, ti_sci::DeviceState::on))
    {
        return 0U;
    }

    return static_cast<std::uint32_t>(ti_sci::get_freq(clock).value_or(0U));
}

void fill_handoff(const Clocks& clocks) noexcept
{
    m4f_handoff::Block& block = m4f_handoff::block();
    fill(reinterpret_cast<std::uintptr_t>(&block), m4f_handoff::bytes);

    const hal::system::UniqueId id = hal::system::unique_id();
    const std::uint64_t boot = hal::system::boot_id();
    const std::uint64_t gtc_hz = ti_sci::get_freq(ti_sci::gtc).value_or(225'000'000U);
    block.version = m4f_handoff::version;
    block.core_hz = clocks.core_hz;
    block.gtc_hz = static_cast<std::uint32_t>(gtc_hz);
    block.rti_hz = clocks.rti_hz;
    block.uart_hz = clocks.uart_hz;
    block.usb_powered = clocks.usb_powered ? 1U : 0U;
    block.i2c_hz = clocks.i2c_hz;
    block.unique_id[0] = id[0];
    block.unique_id[1] = id[1];
    block.unique_id[2] = id[2];
    block.boot_id[0] = static_cast<std::uint32_t>(boot);
    block.boot_id[1] = static_cast<std::uint32_t>(boot >> 32U);
    asm volatile("dmb" : : : "memory");
    block.magic = m4f_handoff::magic;
}

const char* load_and_release(std::uint32_t& core_hz) noexcept
{
    const auto image_bytes = static_cast<std::size_t>(m4f_iram_image_end - m4f_iram_image);

    if (image_bytes > m4f_iram_bytes)
    {
        return "image larger than its IRAM";
    }

    if (!ti_sci::proc_request(ti_sci::proc_m4f))
    {
        return "TI-SCI refused the core";
    }

    if (!ti_sci::set_device(m4f_device, ti_sci::DeviceState::auto_off) || !ti_sci::set_device_resets(m4f_device, 1U) ||
        !ti_sci::set_device(m4f_device, ti_sci::DeviceState::on))
    {
        return "power on with the reset held";
    }

    core_hz = static_cast<std::uint32_t>(ti_sci::get_freq(ti_sci::m4f).value_or(0U));
    const Clocks clocks{core_hz, power(mcu_rti0_clock), power(mcu_uart0_clock), ti_sci::set_device(usb0_device, ti_sci::DeviceState::on), power(i2c0_clock)};
    fill(m4f_iram, m4f_iram_bytes);
    fill(m4f_dram, m4f_dram_bytes);
    copy(m4f_iram, m4f_iram_image, image_bytes);
    fill_handoff(clocks);
    set_rat();

    if (!ti_sci::set_device_resets(m4f_device, 0U))
    {
        return "reset release";
    }

    if (!ti_sci::proc_release(ti_sci::proc_m4f))
    {
        return "TI-SCI release";
    }

    return nullptr;
}

} // namespace

namespace hal::cores
{

Result<void> start_secondaries() noexcept
{
    std::uint32_t core_hz = 0U;
    const auto image_bytes = static_cast<unsigned>(m4f_iram_image_end - m4f_iram_image);

    if (const char* const failed = load_and_release(core_hz); failed != nullptr)
    {
        console::print("  M4F     image %u bytes: not started (%s)\r\n", image_bytes, failed);
        return std::unexpected(Error::unavailable);
    }

    // Until it reaches main(), bounded; then poll() takes over its log.
    const m4f_handoff::Block& block = m4f_handoff::block();
    const std::uint64_t started = time::now_us();

    while (block.state == m4f_handoff::reset && time::now_us() - started < start_timeout_us)
    {
    }

    const bool running = block.state != m4f_handoff::reset && block.state != m4f_handoff::fault;
    const char* const outcome = running ? "started" : (block.state == m4f_handoff::fault ? "FAULTED" : "no answer");
    console::print("  M4F     image %u bytes in its IRAM, %u MHz: %s\r\n", image_bytes, static_cast<unsigned>(core_hz / 1'000'000U), outcome);

    if (!running)
    {
        return std::unexpected(Error::unavailable);
    }

    return {};
}

// The M4F's log, "[M4] " at each line's start; a line not finished yet is
// continued next time.
void poll() noexcept
{
    static bool at_line_start = true;
    static std::uint32_t reported_state = m4f_handoff::reset;
    m4f_handoff::Block& block = m4f_handoff::block();

    if (block.magic != m4f_handoff::magic)
    {
        return;
    }

    const std::uint32_t head = block.log_head;
    asm volatile("dmb" : : : "memory");
    std::uint32_t tail = block.log_tail;

    while (tail != head)
    {
        if (at_line_start)
        {
            console::write("[M4] ");
        }

        const char character = block.log[tail & (m4f_handoff::log_size - 1U)];
        console::write({&character, 1U});
        at_line_start = character == '\n';
        ++tail;
    }

    asm volatile("dmb" : : : "memory");
    block.log_tail = tail;

    if (block.state == m4f_handoff::fault && reported_state != m4f_handoff::fault)
    {
        console::print("\r\n[M4] *** fault: PC 0x%08x CFSR 0x%08x ***\r\n", static_cast<unsigned>(block.fault_pc), static_cast<unsigned>(block.fault_cfsr));
    }

    reported_state = block.state;
}

// Only secondary cores report; the boot core has nothing to tell.
void report_state(const State /*state*/) noexcept
{
}

void heartbeat() noexcept
{
}

} // namespace hal::cores
