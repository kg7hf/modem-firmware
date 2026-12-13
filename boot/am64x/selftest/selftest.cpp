/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The AM64x bring-up self-test, bare metal on R5FSS0-0 (boot/am64x/README.md).
//
// TI's UART bootloader loads it into MSRAM and starts it.  It reports what
// the chip is (part, silicon revision, speed grade, security), how it
// booted and why it last reset, then serves commands on the console
// (MAIN_UART0, J11's Standard port), one per line, no echo:
//
//   i, info          the report again
//   c, clocks        every core's clock from the system firmware (TI-SCI),
//                    and this core's measured against the GTC
//   c a53 MHZ        set the A53 cluster's clock (decimal MHz)
//   t, ddr           test all 2 GiB of DDR: data bus, address lines, every
//                    word with a unique value and its complement (destroys
//                    the DDR's contents)
//   bw, bandwidth    read, write and copy rates of DDR and MSRAM from here
//   cores            start the M4F and A53SS0-0 with their probes: identity,
//                    measured clock, a DDR test and its rates from each
//   f, flash         the OSPI NOR flash: JEDEC ID, SFDP header, status
//   s, scan          read all 64 MiB: CRC-32, and the ranges not erased
//   d OFFSET LENGTH  dump flash bytes (hex arguments): a "DUMP" line, the raw
//                    bytes, then a "CRC32" line (tools/flash_dump.py)
//   e ADDRESS        erase the 256 KiB block at ADDRESS
//   w OFFSET LENGTH CRC32
//                    write: after "SEND", LENGTH raw bytes into DDR; checked,
//                    the blocks erased, programmed and read back
//                    (tools/flash_write.py)
//   r, reset         warm reset of the MAIN domain: the boot ROM runs again
//                    and, on UART boot, waits for the next image
//   b flash | uart | BOOTMODE
//                    boot from the OSPI flash or UART next: rewrites the
//                    latched boot mode (DEVSTAT), then warm-resets
//   ?, help          the command list
//
// Later steps add flash programming, the clocks and the DDR test of the
// board's bring-up plan.  No interrupts, no MPU, no caches: everything polls.

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "console_format.hpp"
#include "cores.hpp"
#include "crc32.hpp"
#include "ddr_test.hpp"
#include "firmware_version.hpp"
#include "gtc.hpp"
#include "ospi_nor.hpp"
#include "r5f_mpu.hpp"
#include "registers.hpp"
#include "ti_sci.hpp"

namespace
{

using selftest::field;
using selftest::reg;

// Registers (TRM; addresses as the R5F sees them, which is the SoC map).
constexpr std::uintptr_t main_uart0 = 0x0280'0000U;        // console
constexpr std::uintptr_t main_ctrl_mmr = 0x4300'0000U;     // CTRL_MMR0_CFG0
constexpr std::uintptr_t mcu_ctrl_mmr = 0x0450'0000U;      // MCU_CTRL_MMR0_CFG0
constexpr std::uintptr_t jtagid = main_ctrl_mmr + 0x14U;   // silicon revision, part
constexpr std::uintptr_t jtag_user_id = main_ctrl_mmr + 0x18U; // part, speed, temperature, package
constexpr std::uintptr_t main_devstat = main_ctrl_mmr + 0x30U; // latched boot mode pins
constexpr std::uintptr_t main_rst_ctrl = main_ctrl_mmr + 0x1'8170U;
constexpr std::uintptr_t main_lock6_kick0 = main_ctrl_mmr + 0x1'9008U;
constexpr std::uintptr_t main_lock0_kick0 = main_ctrl_mmr + 0x1008U;   // partition 0: DEVSTAT
constexpr std::uintptr_t mcu_rst_src = mcu_ctrl_mmr + 0x1'8178U;

constexpr std::uint32_t sw_main_warmrst_mask = 0xFU; // RST_CTRL[3:0]
constexpr std::uint32_t sw_main_warmrst_go = 0x6U;   // the fault-tolerant "do it" value

//------------------------------------------------------------------------
// Console: MAIN_UART0, a 16550-style UART on a 48 MHz functional clock.
//------------------------------------------------------------------------
namespace uart
{

constexpr std::uintptr_t thr_rbr_dll = main_uart0 + 0x00U;
constexpr std::uintptr_t ier_dlh = main_uart0 + 0x04U;
constexpr std::uintptr_t fcr = main_uart0 + 0x08U;
constexpr std::uintptr_t lcr = main_uart0 + 0x0CU;
constexpr std::uintptr_t lsr = main_uart0 + 0x14U;
constexpr std::uintptr_t mdr1 = main_uart0 + 0x20U;

constexpr std::uint32_t lsr_rx_ready = 1U << 0U;
constexpr std::uint32_t lsr_tx_empty = 1U << 5U;
constexpr std::uint32_t divisor_115200 = 26U; // 48 MHz / (16 * 26) = 115385 baud, 0.16 % fast

void init() noexcept
{
    reg(mdr1) = 7U;     // disabled while the divisor changes
    reg(lcr) = 0x83U;   // divisor latch access, 8N1
    reg(thr_rbr_dll) = divisor_115200;
    reg(ier_dlh) = 0U;
    reg(lcr) = 0x03U;   // 8N1
    reg(ier_dlh) = 0U;  // no interrupts
    reg(fcr) = 0x07U;   // FIFOs on and cleared
    reg(mdr1) = 0U;     // UART 16x
}

void put(const char c) noexcept
{
    while ((reg(lsr) & lsr_tx_empty) == 0U)
    {
    }

    reg(thr_rbr_dll) = static_cast<std::uint8_t>(c);
}

[[nodiscard]] bool get(char& c) noexcept
{
    if ((reg(lsr) & lsr_rx_ready) == 0U)
    {
        return false;
    }

    c = static_cast<char>(reg(thr_rbr_dll) & 0xFFU);
    return true;
}

void drain() noexcept
{
    while ((reg(lsr) & lsr_tx_empty) == 0U)
    {
    }
}

} // namespace uart

void write(const std::string_view text) noexcept
{
    for (const char c : text)
    {
        uart::put(c);
    }
}

[[gnu::format(printf, 1, 2)]] void print(const char* format, ...) noexcept
{
    std::array<char, 256> buffer{};
    std::va_list arguments;
    va_start(arguments, format);
    const std::size_t length = console_format::format(buffer, format, arguments);
    va_end(arguments);
    write({buffer.data(), length});
}

//------------------------------------------------------------------------
// The chip.
//------------------------------------------------------------------------
[[nodiscard]] std::uint32_t read_midr() noexcept
{
    std::uint32_t value = 0;
    asm volatile("mrc p15, 0, %0, c0, c0, 0" : "=r"(value));
    return value;
}

[[nodiscard]] std::uint32_t read_mpidr() noexcept
{
    std::uint32_t value = 0;
    asm volatile("mrc p15, 0, %0, c0, c0, 5" : "=r"(value));
    return value;
}

struct Part
{
    std::uint32_t device_id;
    const char* name;
    char features;
};

// Datasheet SPRSP56, Table 4-1: JTAG_USER_ID[31:13] by part and feature code.
constexpr std::array<Part, 12> parts{{
    {0x19464U, "AM6442", 'D'}, {0x19465U, "AM6442", 'E'}, {0x19466U, "AM6442", 'F'},
    {0x19264U, "AM6441", 'D'}, {0x19265U, "AM6441", 'E'}, {0x19266U, "AM6441", 'F'},
    {0x19424U, "AM6422", 'D'},
    {0x19224U, "AM6421", 'D'}, {0x19225U, "AM6421", 'E'}, {0x19226U, "AM6421", 'F'},
    {0x19403U, "AM6412", 'C'},
    {0x19203U, "AM6411", 'C'},
}};

constexpr Part unknown_part{0U, "unknown part", '?'};

[[nodiscard]] const Part& find_part(const std::uint32_t device_id) noexcept
{
    for (const Part& part : parts)
    {
        if (part.device_id == device_id)
        {
            return part;
        }
    }

    return unknown_part;
}

// Datasheet Table 6-1: the speed grade's maximum core clocks in MHz.
struct Grade
{
    char letter;
    unsigned a53;
    unsigned r5f;
    unsigned m4f;
};

constexpr std::array<Grade, 2> grades{{{'S', 1000U, 800U, 400U}, {'K', 800U, 400U, 400U}}};

[[nodiscard]] const char* temperature_range(const std::uint32_t code) noexcept
{
    switch (code)
    {
    case 4U:
        return "-40 to 105 C";
    case 5U:
        return "-40 to 125 C";
    default:
        return "unknown";
    }
}

[[nodiscard]] const char* package(const std::uint32_t code) noexcept
{
    switch (code)
    {
    case 3U:
        return "ANI";
    case 4U:
        return "ALV";
    case 5U:
        return "ALX";
    default:
        return "unknown";
    }
}

// MCU_CTRL_MMR0 RST_SRC: why the chip last reset (write-1-to-clear; the
// self-test only reads it).
struct ResetBit
{
    std::uint32_t mask;
    const char* name;
};

constexpr std::array<ResetBit, 13> reset_bits{{
    {0x0000'0001U, "MCU reset pin"},
    {0x0000'0004U, "MAIN reset request"},
    {0x0000'0010U, "thermal"},
    {0x0000'0100U, "debug"},
    {0x0000'1000U, "DMSC cold"},
    {0x0000'2000U, "DMSC warm"},
    {0x0001'0000U, "software MCU warm"},
    {0x0010'0000U, "software MAIN warm (MCU)"},
    {0x0020'0000U, "software MAIN warm (MAIN)"},
    {0x0100'0000U, "software MAIN POR (MCU)"},
    {0x0200'0000U, "software MAIN POR (MAIN)"},
    {0x4000'0000U, "MAIN ESM error"},
    {0x8000'0000U, "MCU ESM error"},
}};

void report_reset_cause() noexcept
{
    const std::uint32_t source = reg(mcu_rst_src);
    print("  Reset   0x%08x", static_cast<unsigned>(source));

    if (source == 0U)
    {
        write(" (power-on)");
    }

    for (const ResetBit& bit : reset_bits)
    {
        if ((source & bit.mask) != 0U)
        {
            print(" %s", bit.name);
        }
    }

    write("\r\n");
}

} // namespace

// The image's extent (r5f_selftest.ld).
extern "C" std::uint8_t __image_start[];
extern "C" std::uint8_t __image_end[];

namespace
{

void report() noexcept
{
    const std::uint32_t midr = read_midr();
    const std::uint32_t mpidr = read_mpidr();
    const std::uint32_t id = reg(jtagid);
    const std::uint32_t user = reg(jtag_user_id);

    print("\r\nAM64x self-test on R5FSS%u-%u\r\n", static_cast<unsigned>(field(mpidr, 15U, 8U)), static_cast<unsigned>(field(mpidr, 7U, 0U)));
    print("  Build   %s\r\n", firmware_version::firmware);
    print("  MIDR    0x%08x   MPIDR 0x%08x\r\n", static_cast<unsigned>(midr), static_cast<unsigned>(mpidr));

    const Part& part = find_part(field(user, 31U, 13U));
    const std::uint32_t variant = field(id, 31U, 28U);
    print("  Part    %s feature %c, SR%u.0, JTAGID 0x%08x, JTAG_USER_ID 0x%08x\r\n", part.name, part.features,
          static_cast<unsigned>(variant + 1U), static_cast<unsigned>(id), static_cast<unsigned>(user));

    // SPEED holds the grade's letter as its position in the alphabet (K = 11, S = 19).
    const std::uint32_t speed = field(user, 10U, 6U);
    const char letter = (speed >= 1U && speed <= 26U) ? static_cast<char>('A' + speed - 1U) : '?';
    print("  Grade   %c", letter);

    for (const Grade& grade : grades)
    {
        if (grade.letter == letter)
        {
            print(" (rated A53 %u, R5F %u, M4F %u MHz)", grade.a53, grade.r5f, grade.m4f);
        }
    }

    print(", %s, %s, %s, package %s\r\n", field(user, 12U, 12U) != 0U ? "secure" : "GP",
          field(user, 11U, 11U) != 0U ? "functional safety" : "no functional safety", temperature_range(field(user, 5U, 3U)),
          package(field(user, 2U, 0U)));
    print("  Boot    DEVSTAT 0x%08x\r\n", static_cast<unsigned>(reg(main_devstat)));
    report_reset_cause();
    print("  Image   0x%08x - 0x%08x\r\n", static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(__image_start)),
          static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(__image_end)));
    print("  Memory  MPU on; MSRAM and DDR write-back cached; data cache %s\r\n", r5f_mpu::data_cache_enabled() ? "on" : "OFF");
}

void help() noexcept
{
    write("Commands (one per line, hex numbers): i = report, c = clocks, c a53 MHZ = set the A53 clock (decimal),\r\n"
          "  t = test all 2 GiB of DDR (destroys it, about a minute), bw = memory bandwidth,\r\n"
          "  cores = start the M4F and A53 0 with their probes (once per boot),\r\n"
          "  f = flash ID, s = scan flash, d OFFSET LENGTH = dump,\r\n"
          "  e ADDRESS = erase a 256 KiB block, w OFFSET LENGTH CRC32 = write (then the bytes),\r\n"
          "  r = warm reset (back to the boot ROM), b flash|uart|BOOTMODE = boot from it next (warm reset),\r\n"
          "  ? = this list\r\n");
}

// Warm reset of the MAIN domain (both R5F clusters, the A53s, the MAIN
// peripherals): the boot ROM runs again with the boot mode latched at
// power-on.  RST_CTRL sits in partition 6 of the MAIN control MMR, which
// is write-protected until both kick registers hold their keys.
[[noreturn]] void warm_reset() noexcept
{
    write("Warm reset\r\n");
    uart::drain();
    selftest::unlock_partition(main_lock6_kick0);
    reg(main_rst_ctrl) = (reg(main_rst_ctrl) & ~sw_main_warmrst_mask) | sw_main_warmrst_go;

    for (;;)
    {
        asm volatile("wfi");
    }
}

// MAIN_DEVSTAT[15:0] holds the boot mode pins latched at power-on, and is
// writable: the boot ROM boots from what it holds on a warm reset (proven
// on the SK).  "b" rewrites it and warm-resets, so a running image picks
// the next boot device without touching the switches; a power cycle
// latches the switches again.  BOOTMODE[6:3] is the primary device (TRM
// Table 4-4: 0111 UART, 1110 xSPI), [9:7] its configuration.  The SK's
// Semper flash boots in xSPI mode with SFDP ([9] = 1), as TI's SK setting
// 0x0273 does; the plain OSPI mode (0001) reads 1S-1S-8S, which it does
// not answer.  The backup device ([12:10], UART here) is kept.
constexpr std::uint32_t bootmode_primary_mask = (0xFU << 3U) | (0x7U << 7U); // device and its configuration
constexpr std::uint32_t bootmode_uart = 0x7U << 3U;
constexpr std::uint32_t bootmode_xspi_sfdp = (0xEU << 3U) | (1U << 9U);

[[noreturn]] void boot_from(const std::uint32_t bootmode) noexcept
{
    selftest::unlock_partition(main_lock0_kick0);
    reg(main_devstat) = bootmode;
    print("  Boot    DEVSTAT now 0x%08x\r\n", static_cast<unsigned>(reg(main_devstat)));
    warm_reset();
}

//------------------------------------------------------------------------
// The OSPI NOR flash.
//------------------------------------------------------------------------
void flash_report() noexcept
{
    ospi_nor::init();
    const ospi_nor::Id id = ospi_nor::read_id();
    print("  Flash   JEDEC ID %02x %02x %02x %02x %02x %02x (%s), status 0x%02x, OSPI clock reference / %u\r\n", id.bytes[0], id.bytes[1],
          id.bytes[2], id.bytes[3], id.bytes[4], id.bytes[5], ospi_nor::id_is_s28hs512t(id) ? "S28HS512T" : "unexpected",
          ospi_nor::read_status(), ospi_nor::clock_divider());

    std::array<std::uint8_t, 16> sfdp{};
    ospi_nor::read_sfdp(0U, sfdp);
    const bool signature = sfdp[0] == 'S' && sfdp[1] == 'F' && sfdp[2] == 'D' && sfdp[3] == 'P';
    print("  SFDP    %s, revision %u.%u, %u parameter headers; first: ID 0x%02x, revision %u.%u, %u dwords\r\n",
          signature ? "signature ok" : "NO SIGNATURE", sfdp[5], sfdp[4], sfdp[6] + 1U, sfdp[8], sfdp[10], sfdp[9], sfdp[11]);
}

[[nodiscard]] std::uint32_t read_word(const std::uint32_t offset) noexcept
{
    return *reinterpret_cast<const volatile std::uint32_t*>(ospi_nor::window + offset);
}

// Every byte, through the memory-mapped window: the CRC-32 of the whole
// flash and the 4 KiB-aligned ranges that are not erased (0xFF).
void flash_scan() noexcept
{
    constexpr std::uint32_t chunk = 4096U;
    constexpr std::uint32_t dot_every = 4U * 1024U * 1024U;
    constexpr unsigned max_ranges = 32U;

    ospi_nor::init();
    write("  Scan    ");
    crc32::Crc crc;
    std::array<std::uint32_t, max_ranges * 2U> ranges{};
    unsigned range_count = 0;
    bool in_range = false;
    std::uint32_t used = 0;

    for (std::uint32_t offset = 0; offset < ospi_nor::flash_bytes; offset += chunk)
    {
        std::uint32_t all = 0xFFFF'FFFFU;

        for (std::uint32_t i = 0; i < chunk; i += 4U)
        {
            const std::uint32_t word = read_word(offset + i);
            all &= word;

            for (unsigned b = 0; b < 4U; ++b)
            {
                crc.add(static_cast<std::uint8_t>(word >> (8U * b)));
            }
        }

        const bool blank = all == 0xFFFF'FFFFU;
        used += blank ? 0U : chunk;

        if (!blank && !in_range && range_count < max_ranges)
        {
            ranges[2U * range_count] = offset;
            in_range = true;
        }
        else if (blank && in_range)
        {
            ranges[2U * range_count + 1U] = offset;
            ++range_count;
            in_range = false;
        }

        if ((offset + chunk) % dot_every == 0U)
        {
            uart::put('.');
        }
    }

    if (in_range)
    {
        ranges[2U * range_count + 1U] = ospi_nor::flash_bytes;
        ++range_count;
    }

    print("\r\n  Flash   CRC32 0x%08x over %u bytes; %u KiB not erased in %u ranges%s\r\n", static_cast<unsigned>(crc.value()),
          static_cast<unsigned>(ospi_nor::flash_bytes), static_cast<unsigned>(used / 1024U), range_count,
          range_count == max_ranges ? " (list cut at 32)" : "");

    for (unsigned r = 0; r < range_count; ++r)
    {
        print("          0x%08x - 0x%08x (%u KiB)\r\n", static_cast<unsigned>(ranges[2U * r]), static_cast<unsigned>(ranges[2U * r + 1U]),
              static_cast<unsigned>((ranges[2U * r + 1U] - ranges[2U * r]) / 1024U));
    }
}

// "DUMP offset length", the raw bytes, then "CRC32 value" (tools/flash_dump.py).
void flash_dump(const std::uint32_t offset, const std::uint32_t length) noexcept
{
    if (offset >= ospi_nor::flash_bytes || length == 0U || length > ospi_nor::flash_bytes - offset)
    {
        write("  ERROR   dump: the range is outside the flash\r\n");
        return;
    }

    ospi_nor::init();
    print("DUMP %08x %08x\r\n", static_cast<unsigned>(offset), static_cast<unsigned>(length));
    crc32::Crc crc;

    for (std::uint32_t i = 0; i < length; ++i)
    {
        const std::uint8_t byte = ospi_nor::window[offset + i];
        crc.add(byte);
        uart::put(static_cast<char>(byte));
    }

    print("\r\nCRC32 %08x\r\n", static_cast<unsigned>(crc.value()));
}

void flash_erase(const std::uint32_t address) noexcept
{
    ospi_nor::init();
    const ospi_nor::Result result = ospi_nor::erase_block(address);
    print("  Erase   0x%08x (256 KiB): %s\r\n", static_cast<unsigned>(address), ospi_nor::to_string(result));
}

// The receive buffer for "w": DDR, which TI's bootloader has brought up.
std::uint8_t* const receive_buffer = reinterpret_cast<std::uint8_t*>(0x8000'0000U);
constexpr std::uint32_t receive_max = 16U * 1024U * 1024U;
constexpr std::uint32_t receive_idle_polls = 50'000'000U; // several seconds without a byte

// "w OFFSET LENGTH CRC": take LENGTH raw bytes after "SEND", check their
// CRC-32, erase the 256 KiB blocks they cover (OFFSET block-aligned), program
// them page by page and read them back (tools/flash_write.py).
void flash_write(const std::uint32_t offset, const std::uint32_t length, const std::uint32_t expected_crc) noexcept
{
    if (offset % ospi_nor::block_bytes != 0U || length == 0U || length > receive_max || length > ospi_nor::flash_bytes - offset)
    {
        write("  ERROR   write: OFFSET must be 256 KiB-aligned and the range inside the flash (16 MiB at most)\r\n");
        return;
    }

    write("SEND\r\n");
    crc32::Crc crc;

    for (std::uint32_t i = 0; i < length; ++i)
    {
        char c = 0;
        std::uint32_t polls = 0;

        while (!uart::get(c))
        {
            if (++polls == receive_idle_polls)
            {
                print("  ERROR   write: received %u of %u bytes\r\n", static_cast<unsigned>(i), static_cast<unsigned>(length));
                return;
            }
        }

        receive_buffer[i] = static_cast<std::uint8_t>(c);
        crc.add(static_cast<std::uint8_t>(c));
    }

    if (crc.value() != expected_crc)
    {
        print("  ERROR   write: CRC32 0x%08x received, 0x%08x expected\r\n", static_cast<unsigned>(crc.value()), static_cast<unsigned>(expected_crc));
        return;
    }

    ospi_nor::init();
    const std::uint32_t padded = (length + ospi_nor::page_bytes - 1U) / ospi_nor::page_bytes * ospi_nor::page_bytes;

    for (std::uint32_t i = length; i < padded; ++i)
    {
        receive_buffer[i] = 0xFFU; // the unused end of the last page stays erased
    }

    for (std::uint32_t block = offset; block < offset + length; block += ospi_nor::block_bytes)
    {
        if (const ospi_nor::Result result = ospi_nor::erase_block(block); result != ospi_nor::Result::ok)
        {
            print("  ERROR   write: erase at 0x%08x: %s\r\n", static_cast<unsigned>(block), ospi_nor::to_string(result));
            return;
        }

        uart::put('e');
    }

    for (std::uint32_t done = 0; done < padded; done += ospi_nor::page_bytes)
    {
        const std::span<const std::uint8_t, ospi_nor::page_bytes> page{receive_buffer + done, ospi_nor::page_bytes};

        if (const ospi_nor::Result result = ospi_nor::program_page(offset + done, page); result != ospi_nor::Result::ok)
        {
            print("\r\n  ERROR   write: program at 0x%08x: %s\r\n", static_cast<unsigned>(offset + done), ospi_nor::to_string(result));
            return;
        }

        if (done % (64U * 1024U) == 0U)
        {
            uart::put('p');
        }
    }

    crc32::Crc check;

    for (std::uint32_t i = 0; i < length; ++i)
    {
        const std::uint8_t byte = ospi_nor::window[offset + i];

        if (byte != receive_buffer[i])
        {
            print("\r\n  ERROR   write: verify at 0x%08x: 0x%02x, wrote 0x%02x\r\n", static_cast<unsigned>(offset + i), byte, receive_buffer[i]);
            return;
        }

        check.add(byte);
    }

    print("\r\n  Write   %u bytes at 0x%08x, CRC32 0x%08x read back\r\n", static_cast<unsigned>(length), static_cast<unsigned>(offset),
          static_cast<unsigned>(check.value()));
}

//------------------------------------------------------------------------
// Clocks, through TI-SCI (the system firmware owns them).
//------------------------------------------------------------------------

// The R5F's cycle counter (PMU PMCCNTR), 32 bits.
void cycle_counter_start() noexcept
{
    asm volatile("mcr p15, 0, %0, c9, c12, 0" : : "r"(0x5U));         // PMCR: enable, reset the cycle counter
    asm volatile("mcr p15, 0, %0, c9, c12, 1" : : "r"(1U << 31U));    // PMCNTENSET: the cycle counter
}

[[nodiscard]] std::uint32_t cycles() noexcept
{
    std::uint32_t value = 0;
    asm volatile("mrc p15, 0, %0, c9, c13, 0" : "=r"(value));
    return value;
}

// This core's clock: cycles counted over about 100 ms of the GTC.
[[nodiscard]] std::uint64_t measure_r5f_hz(const std::uint64_t gtc_hz) noexcept
{
    if (gtc_hz == 0U)
    {
        return 0U;
    }

    gtc::start();
    cycle_counter_start();
    const std::uint64_t start = gtc::count();
    const std::uint32_t cycles_start = cycles();
    const std::uint64_t span = gtc_hz / 10U;
    std::uint64_t now = start;
    std::uint32_t guard = 0;

    while (now - start < span)
    {
        now = gtc::count();

        if (++guard == 200'000'000U) // the GTC is not counting
        {
            return 0U;
        }
    }

    const std::uint32_t counted = cycles() - cycles_start;
    return static_cast<std::uint64_t>(counted) * gtc_hz / (now - start);
}

void print_hz(const char* name, const std::optional<std::uint64_t> hz) noexcept
{
    if (!hz)
    {
        print("  %-8s no answer\r\n", name);
        return;
    }

    const std::uint64_t khz = (*hz + 500U) / 1000U;
    print("  %-8s %4u.%03u MHz\r\n", name, static_cast<unsigned>(khz / 1000U), static_cast<unsigned>(khz % 1000U));
}

void clock_report() noexcept
{
    if (const std::optional<ti_sci::Version> v = ti_sci::version())
    {
        print("  SYSFW   %s, version %u.%u.%u, ABI %u.%u\r\n", v->description.data(), static_cast<unsigned>(v->version), v->sub_version,
              v->patch_version, v->abi_major, v->abi_minor);
    }
    else
    {
        write("  SYSFW   no answer on TI-SCI\r\n");
        return;
    }

    print_hz("A53 0", ti_sci::get_freq(ti_sci::a53_0));
    print_hz("A53 1", ti_sci::get_freq(ti_sci::a53_1));
    print_hz("R5F 0-0", ti_sci::get_freq(ti_sci::r5f0_0));
    print_hz("R5F 0-1", ti_sci::get_freq(ti_sci::r5f0_1));
    print_hz("R5F 1-0", ti_sci::get_freq(ti_sci::r5f1_0));
    print_hz("R5F 1-1", ti_sci::get_freq(ti_sci::r5f1_1));
    print_hz("M4F", ti_sci::get_freq(ti_sci::m4f));
    print_hz("DDR PLL", ti_sci::get_freq(ti_sci::ddr));
    print_hz("OSPI ref", ti_sci::get_freq(ti_sci::ospi));

    // Both R5F clusters must run split (four independent cores), not lockstep.
    for (const std::uint8_t cluster : {ti_sci::proc_r5f_cluster0, ti_sci::proc_r5f_cluster1})
    {
        const unsigned number = cluster == ti_sci::proc_r5f_cluster0 ? 0U : 1U;

        if (const std::optional<ti_sci::ProcStatus> s = ti_sci::proc_get_status(cluster))
        {
            print("  R5FSS%u  %s (config 0x%08x, status 0x%08x)%s\r\n", number,
                  (s->config_flags & ti_sci::config_r5_lockstep) != 0U ? "LOCKSTEP" : "split", static_cast<unsigned>(s->config_flags),
                  static_cast<unsigned>(s->status_flags), (s->status_flags & ti_sci::status_r5_singlecore_only) != 0U ? ", single-core only" : "");
        }
        else
        {
            print("  R5FSS%u  no status from TI-SCI\r\n", number);
        }
    }
    const std::optional<std::uint64_t> gtc_hz = ti_sci::get_freq(ti_sci::gtc);
    print_hz("GTC", gtc_hz);

    const std::uint64_t measured = measure_r5f_hz(gtc_hz.value_or(0U));

    if (measured == 0U)
    {
        write("  R5F 0-0 measured: the GTC is not counting\r\n");
    }
    else
    {
        print_hz("R5F 0-0 measured (cycles against the GTC)", measured);
    }
}

void set_a53_clock(const std::uint32_t mhz) noexcept
{
    const std::uint64_t hz = static_cast<std::uint64_t>(mhz) * 1'000'000U;
    const bool ok = ti_sci::set_freq(ti_sci::a53_0, hz);
    print("  A53     set %u MHz: %s\r\n", static_cast<unsigned>(mhz), ok ? "acknowledged" : "REFUSED");
    print_hz("A53 0", ti_sci::get_freq(ti_sci::a53_0));
    print_hz("A53 1", ti_sci::get_freq(ti_sci::a53_1));
}

//------------------------------------------------------------------------
// The DDR (ddr_test.cpp): test and bandwidth.
//------------------------------------------------------------------------
void report_result(const char* name, const ddr_test::Result& result) noexcept
{
    if (result.errors == 0U)
    {
        print("  DDR     %s PASS\r\n", name);
    }
    else
    {
        print("  DDR     %s FAIL: %u errors, first at 0x%08x: wrote 0x%08x, read 0x%08x\r\n", name, static_cast<unsigned>(result.errors),
              static_cast<unsigned>(result.first_address), static_cast<unsigned>(result.expected), static_cast<unsigned>(result.actual));
    }
}

void dot() noexcept
{
    uart::put('.');
}

// The bus tests with the data cache off (each access reaches the DDR),
// then the 2 GiB sweep with a unique value per word and with its
// complement, cached.  Destroys the DDR's contents.
void ddr_full_test() noexcept
{
    const std::uint64_t start = gtc::count();
    r5f_mpu::data_cache_off();
    const ddr_test::Result data = ddr_test::data_bus();
    const ddr_test::Result address = ddr_test::address_bus();
    r5f_mpu::data_cache_on();
    report_result("data bus (walking 1 and 0)", data);
    report_result("address lines (2^2 .. 2^30 and the last word)", address);

    write("  DDR     2 GiB, unique value per word ");
    const ddr_test::Result plain = ddr_test::sweep(false, dot);
    write("\r\n");
    report_result("2 GiB unique values", plain);
    write("  DDR     2 GiB, complement ");
    const ddr_test::Result complement = ddr_test::sweep(true, dot);
    write("\r\n");
    report_result("2 GiB complement", complement);

    const std::uint64_t gtc_hz = ti_sci::get_freq(ti_sci::gtc).value_or(0U);

    if (gtc_hz != 0U)
    {
        print("  DDR     took %u s\r\n", static_cast<unsigned>((gtc::count() - start) / gtc_hz));
    }

    const bool pass = data.errors == 0U && address.errors == 0U && plain.errors == 0U && complement.errors == 0U;
    print("  DDR     %s\r\n", pass ? "2048 MiB PASS" : "FAIL");
}

void print_rate(const char* name, const std::uint64_t bytes_per_second) noexcept
{
    print("  %-34s %5u MB/s\r\n", name, static_cast<unsigned>(bytes_per_second / 1'000'000U));
}

// Read, write and copy rates from this core, cached and not.
void bandwidth() noexcept
{
    const std::uint64_t gtc_hz = ti_sci::get_freq(ti_sci::gtc).value_or(0U);

    if (gtc_hz == 0U)
    {
        write("  ERROR   no GTC rate from TI-SCI\r\n");
        return;
    }

    gtc::start();
    constexpr std::uintptr_t ddr_a = ddr_test::base;
    constexpr std::uintptr_t ddr_b = ddr_test::base + 0x1000'0000U;
    constexpr std::uint32_t ddr_bytes = 32U * 1024U * 1024U;
    // MSRAM scratch between the self-test (0x70080000 - 0x700BFFFF) and the
    // last 128 KiB, which the device manager's firmware uses at run time
    // (SDK MEMORY_MAP page; writing there stops TI-SCI from answering).
    constexpr std::uintptr_t msram_a = 0x700C'0000U;
    constexpr std::uintptr_t msram_b = 0x7010'0000U;
    constexpr std::uint32_t msram_bytes = 256U * 1024U;

    write("  Bandwidth from R5F 0-0 (800 MHz), 64-bit accesses:\r\n");
    print_rate("DDR read, cached", ddr_test::read_rate(ddr_a, ddr_bytes, gtc_hz));
    print_rate("DDR write, cached", ddr_test::write_rate(ddr_a, ddr_bytes, gtc_hz));
    print_rate("DDR copy, cached", ddr_test::copy_rate(ddr_a, ddr_b, ddr_bytes, gtc_hz));
    print_rate("MSRAM read, cached", ddr_test::read_rate(msram_a, msram_bytes, gtc_hz));
    print_rate("MSRAM write, cached", ddr_test::write_rate(msram_a, msram_bytes, gtc_hz));
    print_rate("MSRAM copy, cached", ddr_test::copy_rate(msram_a, msram_b, msram_bytes, gtc_hz));
    r5f_mpu::data_cache_off();
    print_rate("DDR read, uncached", ddr_test::read_rate(ddr_a, ddr_bytes / 8U, gtc_hz));
    print_rate("DDR write, uncached", ddr_test::write_rate(ddr_a, ddr_bytes / 8U, gtc_hz));
    print_rate("MSRAM read, uncached", ddr_test::read_rate(msram_a, msram_bytes, gtc_hz));
    r5f_mpu::data_cache_on();
}

//------------------------------------------------------------------------
// The other cores (cores.cpp, m4f_probe/, a53_probe/).
//------------------------------------------------------------------------

// A probe core's clock: its published cycle counter sampled over about
// 100 ms of the GTC.
[[nodiscard]] std::uint64_t measure_probe_hz(const volatile probe::Mailbox& box, const std::uint64_t gtc_hz) noexcept
{
    const std::uint64_t start = gtc::count();
    const std::uint32_t first = box.cycles;
    std::uint64_t now = start;

    while (now - start < gtc_hz / 10U)
    {
        now = gtc::count();
    }

    const std::uint32_t counted = box.cycles - first;
    return static_cast<std::uint64_t>(counted) * gtc_hz / (now - start);
}

void report_probe(const char* name, const volatile probe::Mailbox& box, const std::uint64_t gtc_hz) noexcept
{
    const std::uint64_t deadline = gtc::count() + 2U * gtc_hz;

    while (box.stage != probe::stage_done && gtc::count() < deadline)
    {
    }

    if (box.stage != probe::stage_done || box.magic != probe::magic)
    {
        print("  %-5s   no report (stage %u)\r\n", name, static_cast<unsigned>(box.stage));
        return;
    }

    const std::uint64_t hz = measure_probe_hz(box, gtc_hz);
    print("  %-5s   id 0x%08x, affinity 0x%08x, EL%u, control 0x%08x\r\n", name, static_cast<unsigned>(box.id),
          static_cast<unsigned>(box.affinity), static_cast<unsigned>(box.level), static_cast<unsigned>(box.control));
    print_hz(name, hz);
    const unsigned mib = static_cast<unsigned>(box.ddr_bytes / (1024U * 1024U));

    if (box.ddr_errors == 0U)
    {
        print("  %-5s   DDR %u MiB at 0x%08x PASS\r\n", name, mib, static_cast<unsigned>(box.ddr_address));
    }
    else
    {
        print("  %-5s   DDR %u MiB at 0x%08x FAIL: %u errors, first at +0x%x\r\n", name, mib, static_cast<unsigned>(box.ddr_address),
              static_cast<unsigned>(box.ddr_errors), static_cast<unsigned>(box.ddr_first_bad));
    }

    auto rate = [&](const std::uint32_t bytes, const std::uint32_t cycles) noexcept {
        return cycles == 0U ? 0U : static_cast<unsigned>(static_cast<std::uint64_t>(bytes) * hz / cycles / 1'000'000U);
    };
    print("  %-5s   DDR write %u MB/s, read %u MB/s, copy %u MB/s\r\n", name, rate(box.ddr_bytes, box.write_cycles),
          rate(box.ddr_bytes, box.read_cycles), rate(box.ddr_bytes / 2U, box.copy_cycles));
}

void start_cores() noexcept
{
    const std::uint64_t gtc_hz = ti_sci::get_freq(ti_sci::gtc).value_or(0U);

    if (gtc_hz == 0U)
    {
        write("  ERROR   no GTC rate from TI-SCI\r\n");
        return;
    }

    gtc::start();

    if (const cores::Started m4f = cores::start_m4f(); !m4f.ok)
    {
        print("  M4F     start failed at %s\r\n", m4f.failed_step);
    }
    else
    {
        report_probe("M4F", cores::m4f_mailbox(), gtc_hz);
    }

    if (const cores::Started a53 = cores::start_a53(); !a53.ok)
    {
        print("  A53 0   start failed at %s\r\n", a53.failed_step);
    }
    else
    {
        report_probe("A53 0", cores::a53_mailbox(), gtc_hz);
    }
}

//------------------------------------------------------------------------
// Commands.
//------------------------------------------------------------------------
[[nodiscard]] bool parse_hex(std::string_view& text, std::uint32_t& value) noexcept
{
    while (!text.empty() && text.front() == ' ')
    {
        text.remove_prefix(1);
    }

    if (text.starts_with("0x") || text.starts_with("0X"))
    {
        text.remove_prefix(2);
    }

    value = 0;
    std::size_t digits = 0;

    while (!text.empty() && text.front() != ' ' && digits < 8U)
    {
        const char c = text.front();
        std::uint32_t nibble = 0;

        if (c >= '0' && c <= '9')
        {
            nibble = static_cast<std::uint32_t>(c - '0');
        }
        else if (c >= 'a' && c <= 'f')
        {
            nibble = static_cast<std::uint32_t>(c - 'a' + 10);
        }
        else if (c >= 'A' && c <= 'F')
        {
            nibble = static_cast<std::uint32_t>(c - 'A' + 10);
        }
        else
        {
            return false;
        }

        value = (value << 4U) | nibble;
        text.remove_prefix(1);
        ++digits;
    }

    return digits > 0U && (text.empty() || text.front() == ' ');
}

[[nodiscard]] bool parse_decimal(std::string_view& text, std::uint32_t& value) noexcept
{
    while (!text.empty() && text.front() == ' ')
    {
        text.remove_prefix(1);
    }

    value = 0;
    std::size_t digits = 0;

    while (!text.empty() && text.front() >= '0' && text.front() <= '9' && digits < 9U)
    {
        value = value * 10U + static_cast<std::uint32_t>(text.front() - '0');
        text.remove_prefix(1);
        ++digits;
    }

    return digits > 0U && (text.empty() || text.front() == ' ');
}

void run(std::string_view line) noexcept
{
    // Sliced by hand: substr() can throw, which pulls in abort() and friends.
    const std::size_t space = std::min(line.find(' '), line.size());
    const std::string_view command{line.data(), space};
    std::string_view arguments{line.data() + space, line.size() - space};

    if (command == "i" || command == "info")
    {
        report();
    }
    else if (command == "f" || command == "flash")
    {
        flash_report();
    }
    else if (command == "s" || command == "scan")
    {
        flash_scan();
    }
    else if (command == "d" || command == "dump")
    {
        std::uint32_t offset = 0;
        std::uint32_t length = 0;

        if (parse_hex(arguments, offset) && parse_hex(arguments, length))
        {
            flash_dump(offset, length);
        }
        else
        {
            write("  ERROR   usage: d OFFSET LENGTH (hex)\r\n");
        }
    }
    else if (command == "c" || command == "clocks")
    {
        while (!arguments.empty() && arguments.front() == ' ')
        {
            arguments.remove_prefix(1);
        }

        std::uint32_t mhz = 0;

        if (arguments.empty())
        {
            clock_report();
        }
        else if (arguments.starts_with("a53"))
        {
            arguments.remove_prefix(3);

            if (parse_decimal(arguments, mhz) && mhz > 0U && mhz <= 2000U)
            {
                set_a53_clock(mhz);
            }
            else
            {
                write("  ERROR   usage: c a53 MHZ (decimal)\r\n");
            }
        }
        else
        {
            write("  ERROR   usage: c | c a53 MHZ\r\n");
        }
    }
    else if (command == "t" || command == "ddr")
    {
        ddr_full_test();
    }
    else if (command == "bw" || command == "bandwidth")
    {
        bandwidth();
    }
    else if (command == "cores")
    {
        start_cores();
    }
    else if (command == "e" || command == "erase")
    {
        std::uint32_t address = 0;

        if (parse_hex(arguments, address))
        {
            flash_erase(address);
        }
        else
        {
            write("  ERROR   usage: e ADDRESS (hex, 256 KiB-aligned)\r\n");
        }
    }
    else if (command == "w" || command == "write")
    {
        std::uint32_t offset = 0;
        std::uint32_t length = 0;
        std::uint32_t crc = 0;

        if (parse_hex(arguments, offset) && parse_hex(arguments, length) && parse_hex(arguments, crc))
        {
            flash_write(offset, length, crc);
        }
        else
        {
            write("  ERROR   usage: w OFFSET LENGTH CRC32 (hex), then the bytes\r\n");
        }
    }
    else if (command == "r" || command == "reset")
    {
        warm_reset();
    }
    else if (command == "b" || command == "boot")
    {
        while (!arguments.empty() && arguments.front() == ' ')
        {
            arguments.remove_prefix(1);
        }

        const std::uint32_t now = reg(main_devstat) & 0xFFFFU;
        std::uint32_t raw = 0;

        if (arguments == "flash")
        {
            boot_from((now & ~bootmode_primary_mask) | bootmode_xspi_sfdp);
        }
        else if (arguments == "uart")
        {
            boot_from((now & ~bootmode_primary_mask) | bootmode_uart);
        }
        else if (parse_hex(arguments, raw))
        {
            boot_from(raw & 0xFFFFU);
        }
        else
        {
            write("  ERROR   usage: b flash | uart | BOOTMODE (hex)\r\n");
        }
    }
    else if (command == "?" || command == "help")
    {
        help();
    }
    else
    {
        write("  ERROR   unknown command (? for the list)\r\n");
    }

    write("ok\r\n");
}

} // namespace

extern "C" [[noreturn]] void selftest_main() noexcept
{
    r5f_mpu::enable(); // MSRAM and DDR cached; peripherals and the OSPI window device
    uart::init();
    report();
    help();
    write("selftest ready\r\n");

    std::array<char, 64> line{};
    std::size_t length = 0;

    for (;;)
    {
        char c = 0;

        if (!uart::get(c))
        {
            continue;
        }

        if (c == '\r' || c == '\n')
        {
            if (length > 0U)
            {
                run({line.data(), length});
                length = 0;
            }
        }
        else if (length < line.size())
        {
            line[length++] = c;
        }
    }
}

// An exception: say which and where, then stop (the start-up's fault stubs).
extern "C" [[noreturn]] void selftest_fault(const unsigned kind, const std::uint32_t address) noexcept
{
    static constexpr std::array<const char*, 7> names{"?", "undefined instruction", "SVC", "prefetch abort", "data abort", "IRQ", "FIQ"};
    print("\r\nFAULT %s at 0x%08x\r\n", names[kind < names.size() ? kind : 0U], static_cast<unsigned>(address));

    for (;;)
    {
        asm volatile("wfi");
    }
}
