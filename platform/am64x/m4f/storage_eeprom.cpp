/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// hal::storage on the SK-AM64's M4F: the settings region in the board's
// AT24C512C EEPROM (64 KiB, I2C0 address 0x51, SK guide 2.3.3.8.2.4), so the
// station's settings and radio setup survive a reset and a power cycle.
//
// Layout: the region is the EEPROM's last 66 blocks of 512 bytes
// (0x7C00 - 0xFFFF): the two 32-block Settings slots and the two
// radio-setup blocks (services/ale_station/settings_store.hpp,
// radio_store.hpp).  The start of the EEPROM holds TI's board record
// (magic 0xEE3355AA, board name, MAC addresses); nothing here writes below
// 0x7C00.
//
// I2C0 is polled at 400 kHz.  R5FSS0-0 powers it through TI-SCI and hands
// over its functional clock (m4f_handoff i2c_hz); the pads are set here.
// Register offsets and bits: TI's CSL (cslr_i2c.h).  A block write is four
// 128-byte page writes, each followed by the part's write cycle (5 ms
// maximum), found by polling for the acknowledgment: about 35 ms a block.
// A block read is about 12 ms.
//
// If the EEPROM does not answer, the region falls back to RAM, as before:
// settings and the radio setup apply and read back until a restart.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

#include "hal/console.hpp"
#include "hal/storage.hpp"
#include "hal/time.hpp"
#include "m4f_handoff.hpp"
#include "m4f_registers.hpp"

namespace
{

using m4f::reg;
using m4f::soc;

// Pads (MAIN PADCFG_CTRL0: pads at 0x000F4000, lock partition 1 kicked at
// 0x000F5008).  Mode 0 with the receiver on: SCL and SDA are open drain and
// the board pulls them up.
constexpr std::uintptr_t pad_kick = soc(0x000F'5008U);
constexpr std::uintptr_t pad_scl = soc(0x000F'4260U); // PADCONFIG152, I2C0_SCL
constexpr std::uintptr_t pad_sda = soc(0x000F'4264U); // PADCONFIG153, I2C0_SDA
constexpr std::uint32_t pad_i2c = (1U << 18U) | (1U << 16U); // input enable, pull disabled, mode 0

constexpr std::uintptr_t i2c0 = soc(0x2000'0000U);
constexpr std::uintptr_t i2c_sysc = i2c0 + 0x10U;
constexpr std::uintptr_t i2c_irqstatus_raw = i2c0 + 0x24U;
constexpr std::uintptr_t i2c_irqstatus = i2c0 + 0x28U; // write 1 to clear
constexpr std::uintptr_t i2c_syss = i2c0 + 0x90U;
constexpr std::uintptr_t i2c_buf = i2c0 + 0x94U;
constexpr std::uintptr_t i2c_cnt = i2c0 + 0x98U;
constexpr std::uintptr_t i2c_data = i2c0 + 0x9CU;
constexpr std::uintptr_t i2c_con = i2c0 + 0xA4U;
constexpr std::uintptr_t i2c_sa = i2c0 + 0xACU;
constexpr std::uintptr_t i2c_psc = i2c0 + 0xB0U;
constexpr std::uintptr_t i2c_scll = i2c0 + 0xB4U;
constexpr std::uintptr_t i2c_sclh = i2c0 + 0xB8U;

constexpr std::uint32_t sysc_soft_reset = 1U << 1U;
constexpr std::uint32_t syss_reset_done = 1U << 0U;
constexpr std::uint32_t buf_clear_fifos = (1U << 6U) | (1U << 14U);
constexpr std::uint32_t con_start = 1U << 0U;
constexpr std::uint32_t con_stop = 1U << 1U;
constexpr std::uint32_t con_transmit = 1U << 9U;
constexpr std::uint32_t con_master = 1U << 10U;
constexpr std::uint32_t con_enable = 1U << 15U;
constexpr std::uint32_t irq_arbitration_lost = 1U << 0U;
constexpr std::uint32_t irq_no_ack = 1U << 1U;
constexpr std::uint32_t irq_access_ready = 1U << 2U;
constexpr std::uint32_t irq_receive_ready = 1U << 3U;
constexpr std::uint32_t irq_transmit_ready = 1U << 4U;
constexpr std::uint32_t irq_bus_busy = 1U << 12U;
constexpr std::uint32_t irq_all = 0x7FFFU;

constexpr std::uint32_t internal_hz = 12'000'000U; // TI's driver: the module's internal clock
constexpr std::uint32_t bus_hz = 400'000U;

constexpr std::uint32_t eeprom_address = 0x51U;
constexpr std::uint32_t eeprom_bytes = 64U * 1024U;
constexpr std::uint32_t page_bytes = 128U;
constexpr std::uint32_t region_blocks = 66U;
constexpr std::uint32_t region_start = eeprom_bytes - (region_blocks * hal::storage::block_bytes); // 0x7C00
constexpr std::uint32_t board_record_magic = 0xEE33'55AAU;

constexpr std::uint64_t transfer_timeout_us = 50'000U;     // a 130-byte write at 400 kHz takes 3.3 ms
constexpr std::uint64_t write_cycle_timeout_us = 20'000U;  // the part's maximum is 5 ms

enum class Medium : std::uint8_t
{
    unopened,
    eeprom,
    ram,
};

Medium medium = Medium::unopened;

// The fallback: the region in RAM, forgotten at a restart.
__attribute__((section(".bss.msram.settings_ram"))) std::uint8_t ram_disk[region_blocks][hal::storage::block_bytes];

[[nodiscard]] bool expired(const std::uint64_t start_us, const std::uint64_t timeout_us) noexcept
{
    return hal::time::now_us() - start_us > timeout_us;
}

[[nodiscard]] bool wait_bus_free() noexcept
{
    const std::uint64_t start = hal::time::now_us();

    while ((reg(i2c_irqstatus_raw) & irq_bus_busy) != 0U)
    {
        if (expired(start, transfer_timeout_us))
        {
            return false;
        }
    }

    return true;
}

// End a transfer that went wrong: a stop, then the status cleared.
void abandon() noexcept
{
    reg(i2c_con) = reg(i2c_con) | con_stop;
    static_cast<void>(wait_bus_free());
    reg(i2c_irqstatus) = irq_all;
    reg(i2c_buf) = buf_clear_fifos;
}

// One master transfer of count bytes (1 .. 65535) to or from the EEPROM:
// a write sends out, a read fills in.  stop ends it with a stop condition;
// without one the bus stays held for a repeated start.
[[nodiscard]] bool transfer(const bool write, std::uint8_t* const bytes, const std::uint32_t count, const bool stop) noexcept
{
    if (write && !wait_bus_free())
    {
        return false;
    }

    reg(i2c_irqstatus) = irq_all;
    reg(i2c_sa) = eeprom_address;
    reg(i2c_cnt) = count;
    reg(i2c_con) = con_enable | con_master | (write ? con_transmit : 0U) | con_start | (stop ? con_stop : 0U);

    std::uint32_t done = 0;
    const std::uint64_t start = hal::time::now_us();

    for (;;)
    {
        const std::uint32_t status = reg(i2c_irqstatus_raw);

        if ((status & (irq_no_ack | irq_arbitration_lost)) != 0U)
        {
            abandon();
            return false;
        }

        if (write && (status & irq_transmit_ready) != 0U && done < count)
        {
            reg(i2c_data) = bytes[done++];
            reg(i2c_irqstatus) = irq_transmit_ready;
            continue;
        }

        if (!write && (status & irq_receive_ready) != 0U && done < count)
        {
            bytes[done++] = static_cast<std::uint8_t>(reg(i2c_data));
            reg(i2c_irqstatus) = irq_receive_ready;
            continue;
        }

        if ((status & irq_access_ready) != 0U)
        {
            reg(i2c_irqstatus) = irq_access_ready;
            return done == count && (!stop || wait_bus_free());
        }

        if (expired(start, transfer_timeout_us))
        {
            abandon();
            return false;
        }
    }
}

// Read count bytes from offset: the offset written, then a repeated start.
[[nodiscard]] bool eeprom_read(const std::uint32_t offset, std::uint8_t* const out, const std::uint32_t count) noexcept
{
    std::uint8_t address[2] = {static_cast<std::uint8_t>(offset >> 8U), static_cast<std::uint8_t>(offset)};
    return transfer(true, address, sizeof(address), false) && transfer(false, out, count, true);
}

// The part ignores its address while it programs: it is ready again once an
// address-only write (which starts no write cycle) is acknowledged.
[[nodiscard]] bool wait_write_cycle(const std::uint32_t offset) noexcept
{
    const std::uint64_t start = hal::time::now_us();
    std::uint8_t address[2] = {static_cast<std::uint8_t>(offset >> 8U), static_cast<std::uint8_t>(offset)};

    while (!transfer(true, address, sizeof(address), true))
    {
        if (expired(start, write_cycle_timeout_us))
        {
            return false;
        }
    }

    return true;
}

[[nodiscard]] bool eeprom_write_page(const std::uint32_t offset, const std::uint8_t* const data) noexcept
{
    std::uint8_t frame[2U + page_bytes];
    frame[0] = static_cast<std::uint8_t>(offset >> 8U);
    frame[1] = static_cast<std::uint8_t>(offset);
    std::copy_n(data, page_bytes, frame + 2U);
    return transfer(true, frame, sizeof(frame), true) && wait_write_cycle(offset);
}

// I2C0 up at 400 kHz, as TI's driver sets it (i2c_v0.c): reset, the
// prescaler to the 12 MHz internal clock, then the SCL low and high times.
[[nodiscard]] bool i2c_init(const std::uint32_t functional_hz) noexcept
{
    m4f::unlock_partition(pad_kick);
    reg(pad_scl) = pad_i2c;
    reg(pad_sda) = pad_i2c;

    reg(i2c_con) = 0U;
    reg(i2c_sysc) = sysc_soft_reset;
    reg(i2c_con) = con_enable;
    const std::uint64_t start = hal::time::now_us();

    while ((reg(i2c_syss) & syss_reset_done) == 0U)
    {
        if (expired(start, transfer_timeout_us))
        {
            return false;
        }
    }

    reg(i2c_con) = 0U;
    const std::uint32_t prescaler = (functional_hz / internal_hz) - 1U;
    const std::uint32_t divisor = (internal_hz + bus_hz - 1U) / bus_hz;
    const std::uint32_t high = divisor / 2U;
    reg(i2c_psc) = prescaler;
    reg(i2c_scll) = (divisor - high) - 7U;
    reg(i2c_sclh) = high - 5U;
    reg(i2c_irqstatus) = irq_all;
    reg(i2c_buf) = buf_clear_fifos;
    reg(i2c_con) = con_enable;
    return true;
}

} // namespace

namespace hal::storage
{

std::uint32_t open(KeepAlive /*keep_alive*/, void* /*context*/) noexcept
{
    const std::uint32_t functional_hz = m4f_handoff::block().i2c_hz;
    std::uint8_t magic[4] = {};

    if (functional_hz >= internal_hz && i2c_init(functional_hz) && eeprom_read(0U, magic, sizeof(magic)))
    {
        const std::uint32_t found = static_cast<std::uint32_t>(magic[0]) | (static_cast<std::uint32_t>(magic[1]) << 8U) |
                                    (static_cast<std::uint32_t>(magic[2]) << 16U) | (static_cast<std::uint32_t>(magic[3]) << 24U);
        hal::console::print("storage: settings in the EEPROM (I2C0 0x%02x, 0x%04x-0xffff), board record %s\r\n", static_cast<unsigned>(eeprom_address),
                            static_cast<unsigned>(region_start), (found == board_record_magic) ? "present" : "not found");
        medium = Medium::eeprom;
    }
    else
    {
        hal::console::print("storage: EEPROM not answering (I2C0 clock %u Hz): settings in RAM until a restart\r\n", static_cast<unsigned>(functional_hz));
        medium = Medium::ram;
    }

    return region_blocks;
}

bool read(const std::uint32_t block, const std::span<std::uint8_t, block_bytes> data) noexcept
{
    if (block >= region_blocks || medium == Medium::unopened)
    {
        return false;
    }

    if (medium == Medium::ram)
    {
        std::copy_n(ram_disk[block], block_bytes, data.begin());
        return true;
    }

    return eeprom_read(region_start + (block * block_bytes), data.data(), block_bytes);
}

bool write(const std::uint32_t block, const std::span<const std::uint8_t, block_bytes> data) noexcept
{
    if (block >= region_blocks || medium == Medium::unopened)
    {
        return false;
    }

    if (medium == Medium::ram)
    {
        std::copy_n(data.begin(), block_bytes, ram_disk[block]);
        return true;
    }

    const std::uint32_t offset = region_start + (block * block_bytes);

    for (std::uint32_t page = 0; page < block_bytes; page += page_bytes)
    {
        if (!eeprom_write_page(offset + page, data.data() + page))
        {
            return false;
        }
    }

    return true;
}

} // namespace hal::storage
