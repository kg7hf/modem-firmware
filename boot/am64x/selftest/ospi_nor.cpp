/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The SK-AM64's OSPI NOR flash on OSPI0 (ospi_nor.hpp).
//
// Register offsets and fields: TI's CSL (cslr_ospi.h, Cadence OSPI);
// addresses: the AM64x TRM memory map; pads: the SDK's pinmux.h.  TI's UART
// bootloader leaves OSPI0 powered with its pads in GPIO mode.

#include "ospi_nor.hpp"

#include "registers.hpp"

namespace ospi_nor
{

namespace
{

using selftest::reg;

// Pads (MAIN PADCFG_CTRL0: pad registers at 0x000F4000, lock partitions 0
// and 1 kicked at 0x000F1008 and 0x000F5008).
constexpr std::uintptr_t padcfg = 0x000F'0000U;
constexpr std::uintptr_t pad_base = padcfg + 0x4000U;
constexpr std::uint32_t pad_mode0 = 0U;
constexpr std::uint32_t pad_pull_disable = 1U << 16U;
constexpr std::uint32_t pad_input_enable = 1U << 18U;

constexpr std::uint32_t pad_clk = 0x0000U;
constexpr std::uint32_t pad_dqs = 0x0008U;
constexpr std::uint32_t pad_d0 = 0x000CU; // D0..D7 at 0x0C..0x28
constexpr std::uint32_t pad_csn0 = 0x002CU;

// OSPI0 controller (FSS0_OSPI0_CTRL).
constexpr std::uintptr_t ctrl = 0x0FC4'0000U;
constexpr std::uintptr_t config = ctrl + 0x00U;
constexpr std::uintptr_t rd_instr = ctrl + 0x04U;
constexpr std::uintptr_t wr_instr = ctrl + 0x08U;
constexpr std::uintptr_t dev_size = ctrl + 0x14U;
constexpr std::uintptr_t sram_partition = ctrl + 0x18U;
constexpr std::uintptr_t ind_ahb_trigger = ctrl + 0x1CU;
constexpr std::uintptr_t write_completion = ctrl + 0x38U;
constexpr std::uintptr_t ind_wr_ctrl = ctrl + 0x70U;
constexpr std::uintptr_t ind_wr_watermark = ctrl + 0x74U;
constexpr std::uintptr_t ind_wr_start = ctrl + 0x78U;
constexpr std::uintptr_t ind_wr_bytes = ctrl + 0x7CU;
constexpr std::uintptr_t cmd_ctrl = ctrl + 0x90U;
constexpr std::uintptr_t cmd_addr = ctrl + 0x94U;
constexpr std::uintptr_t rd_data_lower = ctrl + 0xA0U;
constexpr std::uintptr_t rd_data_upper = ctrl + 0xA4U;

constexpr std::uint32_t config_enable = 1U << 0U;
constexpr std::uint32_t config_dac = 1U << 7U;          // memory-mapped (direct) access
constexpr std::uint32_t config_dtr = 1U << 24U;
constexpr std::uint32_t config_phy = 1U << 3U;
constexpr std::uint32_t config_idle = 1U << 31U;
constexpr unsigned config_baud_shift = 19U;             // divider = 2 * (field + 1)
constexpr std::uint32_t config_baud_mask = 0xFU << config_baud_shift;

// Divide the reference clock by 8 (field 3): about 20 MHz if the reference
// is TI's 166.67 MHz, inside the flash's 50 MHz limit for plain reads.
constexpr std::uint32_t baud_field = 3U;

constexpr std::uint32_t cmd_execute = 1U << 0U;
constexpr std::uint32_t cmd_busy = 1U << 1U;
constexpr unsigned cmd_dummy_shift = 7U;
constexpr unsigned cmd_addr_bytes_shift = 16U;          // field = bytes - 1
constexpr std::uint32_t cmd_addr_enable = 1U << 19U;
constexpr unsigned cmd_read_bytes_shift = 20U;          // field = bytes - 1 (up to 8)
constexpr std::uint32_t cmd_read_enable = 1U << 23U;
constexpr unsigned cmd_opcode_shift = 24U;

// Indirect write: the controller sends a page program per page from its
// SRAM FIFO, which the CPU fills through the data window (DAC off, the
// trigger at offset 0).  The SRAM (128 words) is split 64/64 between
// indirect reads and writes, as in TI's driver: a 256-byte page fits.
constexpr std::uint32_t sram_split = 63U;                // read partition = 64 words
constexpr std::uint32_t ind_wr_start_bit = 1U << 0U;
constexpr std::uint32_t ind_wr_done = 1U << 5U;          // write 1 to clear
constexpr std::uint32_t dac_trigger_outside = 0x0400'0000U; // TI's value while DAC is on
constexpr std::uint32_t write_completion_disable = 1U << 14U;
volatile std::uint32_t* const fifo = reinterpret_cast<volatile std::uint32_t*>(0x6000'0000U);

// The S28HS512T in 1S-1S-1S (Infineon datasheet; TI's SDK configuration).
constexpr std::uint8_t op_read_id = 0x9FU;
constexpr std::uint8_t op_read_sfdp = 0x5AU;   // 3-byte address, 8 dummy cycles
constexpr std::uint8_t op_read_status = 0x05U;
constexpr std::uint8_t op_read_4b = 0x13U;     // 4-byte address, no dummy cycles
constexpr std::uint8_t op_write_enable = 0x06U;
constexpr std::uint8_t op_program_4b = 0x12U;  // page program, 4-byte address
constexpr std::uint8_t op_erase_block_4b = 0xDCU; // 256 KiB, 4-byte address
constexpr std::uint8_t op_erase_sector_4b = 0x21U; // 4 KiB, 4-byte address
constexpr unsigned sfdp_dummy_cycles = 8U;

constexpr std::uint8_t status_wip = 1U << 0U;
constexpr std::uint8_t status_program_error = 1U << 5U;
constexpr std::uint8_t status_erase_error = 1U << 6U;
constexpr std::uint32_t sector_bytes = 4096U;

// Polls of the status register before giving up: a poll takes a few
// microseconds at this clock, a block erase about a second (datasheet max
// several seconds), a page program under a millisecond.
constexpr std::uint32_t busy_polls_max = 20'000'000U;

void wait_idle() noexcept
{
    while ((reg(config) & config_idle) == 0U)
    {
    }
}

// One STIG command that reads up to 8 bytes.
std::uint64_t command_read(const std::uint8_t opcode, const unsigned read_bytes, const bool with_address = false,
                           const std::uint32_t address = 0U, const unsigned address_bytes = 0U, const unsigned dummy = 0U) noexcept
{
    std::uint32_t command = (static_cast<std::uint32_t>(opcode) << cmd_opcode_shift) | cmd_read_enable |
                            (static_cast<std::uint32_t>(read_bytes - 1U) << cmd_read_bytes_shift) | (static_cast<std::uint32_t>(dummy) << cmd_dummy_shift);

    if (with_address)
    {
        reg(cmd_addr) = address;
        command |= cmd_addr_enable | (static_cast<std::uint32_t>(address_bytes - 1U) << cmd_addr_bytes_shift);
    }

    wait_idle();
    reg(cmd_ctrl) = command;
    reg(cmd_ctrl) = command | cmd_execute;

    while ((reg(cmd_ctrl) & cmd_busy) != 0U)
    {
    }

    wait_idle();
    return (static_cast<std::uint64_t>(reg(rd_data_upper)) << 32U) | reg(rd_data_lower);
}

// One STIG command with no data, optionally with a 4-byte address.
void command(const std::uint8_t opcode, const bool with_address = false, const std::uint32_t address = 0U) noexcept
{
    std::uint32_t value = static_cast<std::uint32_t>(opcode) << cmd_opcode_shift;

    if (with_address)
    {
        reg(cmd_addr) = address;
        value |= cmd_addr_enable | (3U << cmd_addr_bytes_shift);
    }

    wait_idle();
    reg(cmd_ctrl) = value;
    reg(cmd_ctrl) = value | cmd_execute;

    while ((reg(cmd_ctrl) & cmd_busy) != 0U)
    {
    }

    wait_idle();
}

[[nodiscard]] Result wait_ready(const std::uint8_t error_bit) noexcept
{
    for (std::uint32_t poll = 0; poll < busy_polls_max; ++poll)
    {
        const std::uint8_t status = read_status();

        if ((status & status_wip) == 0U)
        {
            return (status & error_bit) != 0U ? Result::flash_error : Result::ok;
        }
    }

    return Result::timeout;
}

[[nodiscard]] bool sector_erased(const std::uint32_t address) noexcept
{
    const volatile std::uint32_t* const words = reinterpret_cast<const volatile std::uint32_t*>(window + address);

    for (std::uint32_t i = 0; i < sector_bytes / 4U; ++i)
    {
        if (words[i] != 0xFFFF'FFFFU)
        {
            return false;
        }
    }

    return true;
}

[[nodiscard]] Result erase(const std::uint8_t opcode, const std::uint32_t address) noexcept
{
    command(op_write_enable);
    command(opcode, true, address);
    return wait_ready(status_erase_error);
}

} // namespace

void init() noexcept
{
    selftest::unlock_partition(padcfg + 0x1008U);
    selftest::unlock_partition(padcfg + 0x5008U);
    reg(pad_base + pad_clk) = pad_mode0 | pad_pull_disable;
    reg(pad_base + pad_csn0) = pad_mode0 | pad_pull_disable;
    reg(pad_base + pad_dqs) = pad_mode0 | pad_pull_disable | pad_input_enable;

    for (std::uint32_t pad = pad_d0; pad < pad_csn0; pad += 4U)
    {
        reg(pad_base + pad) = pad_mode0 | pad_pull_disable | pad_input_enable;
    }

    // Plain single-bit SPI, SDR, no PHY: memory-mapped reads with the
    // 4-byte-address read command, 256-byte pages.
    wait_idle();
    reg(config) = reg(config) & ~config_enable;
    std::uint32_t value = reg(config) & ~(config_dtr | config_phy | config_baud_mask);
    value |= config_dac | (baud_field << config_baud_shift);
    reg(config) = value;
    reg(rd_instr) = op_read_4b;                          // single-bit command, address and data; no dummy
    reg(wr_instr) = op_program_4b;                       // the controller sets WEL itself before each program
    reg(dev_size) = (reg(dev_size) & ~0xFFF'FU) | (page_bytes << 4U) | 3U; // 256-byte pages, 4 address bytes
    reg(sram_partition) = sram_split;
    // No hardware polling after a write (TI's driver turns it off for an
    // IP limitation); wait_ready() reads the status instead.
    reg(write_completion) = reg(write_completion) | write_completion_disable;
    reg(ind_ahb_trigger) = dac_trigger_outside;
    reg(config) = value | config_enable;
    wait_idle();
}

const char* to_string(const Result result) noexcept
{
    switch (result)
    {
    case Result::ok:
        return "ok";
    case Result::timeout:
        return "timeout";
    case Result::flash_error:
        return "flash error";
    case Result::not_aligned:
        return "not aligned";
    }

    return "?";
}

Result erase_block(const std::uint32_t address) noexcept
{
    if (address % block_bytes != 0U || address >= flash_bytes)
    {
        return Result::not_aligned;
    }

    if (const Result result = erase(op_erase_block_4b, address); result != Result::ok)
    {
        return result;
    }

    for (std::uint32_t sector = address; sector < address + block_bytes; sector += sector_bytes)
    {
        if (!sector_erased(sector))
        {
            if (const Result result = erase(op_erase_sector_4b, sector); result != Result::ok)
            {
                return result;
            }

            if (!sector_erased(sector))
            {
                return Result::flash_error;
            }
        }
    }

    return Result::ok;
}

Result program_page(const std::uint32_t address, const std::span<const std::uint8_t, page_bytes> data) noexcept
{
    if (address % page_bytes != 0U || address >= flash_bytes)
    {
        return Result::not_aligned;
    }

    // Indirect mode: DAC off, writes to the window's start fill the FIFO.
    wait_idle();
    reg(config) = reg(config) & ~config_dac;
    reg(ind_ahb_trigger) = 0U;
    reg(ind_wr_start) = address;
    reg(ind_wr_bytes) = page_bytes;
    reg(ind_wr_watermark) = 0U;
    reg(ind_wr_ctrl) = ind_wr_start_bit;

    for (std::size_t i = 0; i < page_bytes; i += 4U)
    {
        fifo[0] = static_cast<std::uint32_t>(data[i]) | (static_cast<std::uint32_t>(data[i + 1U]) << 8U) |
                  (static_cast<std::uint32_t>(data[i + 2U]) << 16U) | (static_cast<std::uint32_t>(data[i + 3U]) << 24U);
    }

    Result result = Result::timeout;

    for (std::uint32_t poll = 0; poll < busy_polls_max; ++poll)
    {
        if ((reg(ind_wr_ctrl) & ind_wr_done) != 0U)
        {
            reg(ind_wr_ctrl) = ind_wr_done;
            result = wait_ready(status_program_error);
            break;
        }
    }

    // Back to memory-mapped reads.
    wait_idle();
    reg(ind_ahb_trigger) = dac_trigger_outside;
    reg(config) = reg(config) | config_dac;
    return result;
}

unsigned clock_divider() noexcept
{
    return 2U * (selftest::field(reg(config), 22U, 19U) + 1U);
}

Id read_id() noexcept
{
    const std::uint64_t raw = command_read(op_read_id, 6U);
    Id id{};

    for (std::size_t i = 0; i < id.bytes.size(); ++i)
    {
        id.bytes[i] = static_cast<std::uint8_t>(raw >> (8U * i));
    }

    return id;
}

void read_sfdp(const std::uint32_t address, const std::span<std::uint8_t> out) noexcept
{
    for (std::size_t offset = 0; offset < out.size(); offset += 8U)
    {
        const std::uint64_t raw = command_read(op_read_sfdp, 8U, true, address + static_cast<std::uint32_t>(offset), 3U, sfdp_dummy_cycles);

        for (std::size_t i = 0; i < 8U && offset + i < out.size(); ++i)
        {
            out[offset + i] = static_cast<std::uint8_t>(raw >> (8U * i));
        }
    }
}

std::uint8_t read_status() noexcept
{
    return static_cast<std::uint8_t>(command_read(op_read_status, 1U));
}

bool id_is_s28hs512t(const Id& id) noexcept
{
    return id.bytes[0] == 0x34U && id.bytes[1] == 0x5BU && id.bytes[2] == 0x1AU;
}

} // namespace ospi_nor
