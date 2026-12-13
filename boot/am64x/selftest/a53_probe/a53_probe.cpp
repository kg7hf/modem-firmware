/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The A53 probe for the R5F self-test (selftest/cores.cpp starts it on
// A53SS0-0).
//
// It reports MIDR, MPIDR and its exception level, turns on the MMU and
// caches (the DDR write-back cacheable; MSRAM, holding this code and the
// mailbox, normal non-cacheable so the R5F reads what is written; the rest
// device), tests and times 32 MiB of DDR in its own cycles, then publishes
// its cycle counter for the R5F to measure its clock.  Mailbox: MSRAM
// 0x70150000 (probe_mailbox.hpp).

#include <cstdint>

#include "probe_mailbox.hpp"

namespace
{

constexpr std::uintptr_t mailbox_address = 0x7015'0000U;
constexpr std::uint64_t ddr_block = 0xA000'0000U;
constexpr std::uint32_t ddr_bytes = 32U * 1024U * 1024U;

volatile probe::Mailbox& mailbox() noexcept
{
    return *reinterpret_cast<volatile probe::Mailbox*>(mailbox_address);
}

#define READ_SYSREG(name)                                                                                                                  \
    [] {                                                                                                                                   \
        std::uint64_t value;                                                                                                               \
        asm volatile("mrs %0, " #name : "=r"(value));                                                                                      \
        return value;                                                                                                                      \
    }()

[[nodiscard]] std::uint32_t cycles() noexcept
{
    return static_cast<std::uint32_t>(READ_SYSREG(pmccntr_el0));
}

// Translation tables, 4 KiB granule, 32-bit addresses (T0SZ 32): level 1
// has 1 GiB blocks, the 0x40000000 GiB goes through a level-2 table of
// 2 MiB blocks so MSRAM can be normal memory among the peripherals.
alignas(4096) std::uint64_t level1[4];
alignas(4096) std::uint64_t level2[512];

constexpr std::uint64_t block = 0x1U;
constexpr std::uint64_t table = 0x3U;
constexpr std::uint64_t access_flag = 1U << 10U;
constexpr std::uint64_t inner_shareable = 3U << 8U;
constexpr std::uint64_t attr_device = 0U << 2U;      // MAIR index 0
constexpr std::uint64_t attr_normal_wb = 1U << 2U;   // MAIR index 1
constexpr std::uint64_t mair = 0x00U | (0xFFU << 8U); // index 0 device-nGnRnE, 1 normal write-back

// Write the mailbox's cache line back to MSRAM, where the R5F reads it
// uncached (the mailbox is one 64-byte line, at 0x70150000).
void publish() noexcept
{
    asm volatile("dc cvac, %0\n"
                 "dsb sy"
                 :
                 : "r"(mailbox_address)
                 : "memory");
}

void mmu_on() noexcept
{
    level1[0] = 0x0000'0000U | block | access_flag | attr_device;
    level1[1] = reinterpret_cast<std::uint64_t>(level2) | table;
    level1[2] = 0x8000'0000U | block | access_flag | inner_shareable | attr_normal_wb;
    level1[3] = 0xC000'0000U | block | access_flag | inner_shareable | attr_normal_wb;

    for (std::uint64_t i = 0; i < 512U; ++i)
    {
        const std::uint64_t address = 0x4000'0000U + (i << 21U);
        // MSRAM write-back cacheable: instruction fetches from non-cacheable
        // memory are not cached either, which made every loop fetch its
        // code across the interconnect.  The mailbox is cleaned after each
        // update instead (publish()).
        const bool msram = address >= 0x7000'0000U && address < 0x7020'0000U;
        level2[i] = address | block | access_flag | (msram ? (inner_shareable | attr_normal_wb) : attr_device);
    }

    // T0SZ 32, inner/outer write-back write-allocate walks, inner shareable,
    // 4 KiB granule, 32-bit physical addresses; bits 31 and 23 are RES1.
    const std::uint64_t tcr = 32U | (1U << 8U) | (1U << 10U) | (3U << 12U) | (1U << 23U) | (1UL << 31U);
    asm volatile("msr mair_el3, %0\n"
                 "msr tcr_el3, %1\n"
                 "msr ttbr0_el3, %2\n"
                 "dsb sy\n"
                 "tlbi alle3\n"
                 "dsb sy\n"
                 "isb"
                 :
                 : "r"(mair), "r"(tcr), "r"(reinterpret_cast<std::uint64_t>(level1))
                 : "memory");
    // The Cortex-A53 needs CPUECTLR_EL1.SMPEN set before its caches and MMU
    // are turned on (Cortex-A53 TRM); without it the data cache is not used.
    std::uint64_t cpuectlr = READ_SYSREG(s3_1_c15_c2_1);
    cpuectlr |= 1U << 6U;
    asm volatile("msr s3_1_c15_c2_1, %0\nisb" : : "r"(cpuectlr) : "memory");

    std::uint64_t sctlr = READ_SYSREG(sctlr_el3);
    sctlr |= (1U << 0U) | (1U << 2U) | (1U << 12U); // M, C, I
    asm volatile("msr sctlr_el3, %0\nisb" : : "r"(sctlr) : "memory");
}

void cycle_counter_on() noexcept
{
    std::uint64_t mdcr = READ_SYSREG(mdcr_el3);
    mdcr |= 1U << 17U; // SPME: count in the secure state
    asm volatile("msr mdcr_el3, %0\n"
                 "msr pmccfiltr_el0, xzr\n" // count at every exception level
                 "msr pmcr_el0, %1\n"       // enable, reset the cycle counter
                 "msr pmcntenset_el0, %2\n"
                 "isb"
                 :
                 : "r"(mdcr), "r"(std::uint64_t{0x5U}), "r"(std::uint64_t{1UL << 31U}));
}

} // namespace

extern "C" [[noreturn]] void a53_main() noexcept
{
    volatile probe::Mailbox& box = mailbox();
    box.stage = probe::stage_started;
    box.id = static_cast<std::uint32_t>(READ_SYSREG(midr_el1));
    box.affinity = static_cast<std::uint32_t>(READ_SYSREG(mpidr_el1));
    box.level = static_cast<std::uint32_t>(READ_SYSREG(currentel) >> 2U);
    box.stage = probe::stage_identified;

    cycle_counter_on();
    mmu_on();
    box.control = static_cast<std::uint32_t>(READ_SYSREG(sctlr_el3));
    publish();

    std::uint64_t* const ddr = reinterpret_cast<std::uint64_t*>(ddr_block);
    constexpr std::uint32_t words = ddr_bytes / 8U;
    std::uint32_t errors = 0;
    std::uint32_t first_bad = 0;

    std::uint32_t start = cycles();

    for (std::uint32_t i = 0; i < words; ++i)
    {
        ddr[i] = static_cast<std::uint64_t>(i) * 0x9E37'79B9'7F4A'7C15U;
    }

    asm volatile("dsb sy" : : : "memory");
    box.write_cycles = cycles() - start;
    start = cycles();

    for (std::uint32_t i = 0; i < words; ++i)
    {
        if (ddr[i] != static_cast<std::uint64_t>(i) * 0x9E37'79B9'7F4A'7C15U && errors++ == 0U)
        {
            first_bad = i * 8U;
        }
    }

    box.read_cycles = cycles() - start;
    start = cycles();

    for (std::uint32_t i = 0; i < words / 2U; ++i)
    {
        ddr[words / 2U + i] = ddr[i];
    }

    asm volatile("dsb sy" : : : "memory");
    box.copy_cycles = cycles() - start;
    box.ddr_address = static_cast<std::uint32_t>(ddr_block);
    box.ddr_bytes = ddr_bytes;
    box.ddr_errors = errors;
    box.ddr_first_bad = first_bad;
    box.magic = probe::magic;
    box.stage = probe::stage_done;
    publish();

    for (;;)
    {
        box.cycles = cycles();
        publish();
    }
}
