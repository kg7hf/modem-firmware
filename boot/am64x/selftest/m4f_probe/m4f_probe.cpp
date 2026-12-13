/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The M4F probe for the R5F self-test (selftest/cores.cpp starts it).
//
// Bare metal from the M4F's IRAM (vectors at local 0).  It reports its
// CPUID, tests and times 1 MiB of DDR through its RAT (the R5F maps local
// 0x80000000 to the DDR before releasing it), then publishes its DWT cycle
// counter for the R5F to measure its clock.  Mailbox: its DRAM, local
// 0x00030000 (probe_mailbox.hpp).

#include <cstdint>

#include "probe_mailbox.hpp"

namespace
{

constexpr std::uintptr_t mailbox_address = 0x0003'0000U;
constexpr std::uintptr_t ddr_local = 0x8000'0000U;   // RAT region 0
constexpr std::uint32_t ddr_soc = 0x9000'0000U;      // where it points (cores.cpp)
constexpr std::uint32_t ddr_bytes = 1024U * 1024U;

volatile probe::Mailbox& mailbox() noexcept
{
    return *reinterpret_cast<volatile probe::Mailbox*>(mailbox_address);
}

volatile std::uint32_t& reg(const std::uintptr_t address) noexcept
{
    return *reinterpret_cast<volatile std::uint32_t*>(address);
}

constexpr std::uintptr_t cpuid = 0xE000'ED00U;
constexpr std::uintptr_t demcr = 0xE000'EDFCU;
constexpr std::uintptr_t dwt_ctrl = 0xE000'1000U;
constexpr std::uintptr_t dwt_cyccnt = 0xE000'1004U;

[[nodiscard]] std::uint32_t cycles() noexcept
{
    return reg(dwt_cyccnt);
}

} // namespace

extern "C" [[noreturn]] void m4f_main() noexcept
{
    volatile probe::Mailbox& box = mailbox();
    box.stage = probe::stage_started;
    reg(demcr) = reg(demcr) | (1U << 24U); // TRCENA
    reg(dwt_cyccnt) = 0U;
    reg(dwt_ctrl) = reg(dwt_ctrl) | 1U;    // CYCCNTENA
    box.id = reg(cpuid);
    box.affinity = 0U;
    box.level = 0U;
    box.stage = probe::stage_identified;

    volatile std::uint32_t* const ddr = reinterpret_cast<volatile std::uint32_t*>(ddr_local);
    constexpr std::uint32_t words = ddr_bytes / 4U;
    std::uint32_t errors = 0;
    std::uint32_t first_bad = 0;

    std::uint32_t start = cycles();

    for (std::uint32_t i = 0; i < words; ++i)
    {
        ddr[i] = i * 0x9E37'79B1U;
    }

    box.write_cycles = cycles() - start;
    start = cycles();

    for (std::uint32_t i = 0; i < words; ++i)
    {
        if (ddr[i] != i * 0x9E37'79B1U && errors++ == 0U)
        {
            first_bad = i * 4U;
        }
    }

    box.read_cycles = cycles() - start;
    start = cycles();

    for (std::uint32_t i = 0; i < words / 2U; ++i)
    {
        ddr[words / 2U + i] = ddr[i];
    }

    box.copy_cycles = cycles() - start;
    box.ddr_address = ddr_soc;
    box.ddr_bytes = ddr_bytes;
    box.ddr_errors = errors;
    box.ddr_first_bad = first_bad;
    box.magic = probe::magic;
    box.stage = probe::stage_done;

    for (;;)
    {
        box.cycles = cycles();
    }
}

// Vectors: the initial stack (the top of DRAM) and the reset handler; any
// other exception parks in a loop the R5F sees as no progress.
extern "C" [[noreturn]] void m4f_park() noexcept
{
    for (;;)
    {
    }
}

using Handler = void (*)();

extern "C" std::uint32_t __m4f_stack_top[];

[[gnu::section(".vectors"), gnu::used]] const Handler m4f_vectors[16] = {
    reinterpret_cast<Handler>(__m4f_stack_top), reinterpret_cast<Handler>(m4f_main), reinterpret_cast<Handler>(m4f_park),
    reinterpret_cast<Handler>(m4f_park),        reinterpret_cast<Handler>(m4f_park), reinterpret_cast<Handler>(m4f_park),
    reinterpret_cast<Handler>(m4f_park),        nullptr,                             nullptr,
    nullptr,                                    nullptr,                             reinterpret_cast<Handler>(m4f_park),
    reinterpret_cast<Handler>(m4f_park),        nullptr,                             reinterpret_cast<Handler>(m4f_park),
    reinterpret_cast<Handler>(m4f_park),
};
