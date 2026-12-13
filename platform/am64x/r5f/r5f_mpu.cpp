/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The Cortex-R5F's MPU and caches (r5f_mpu.hpp).
//
// CP15 encodings: Arm Cortex-R5 TRM, "MPU" and "Caches" (c6 region
// registers, c1 SCTLR, c7/c15 cache maintenance).

#include "r5f_mpu.hpp"

#include <cstdint>

namespace r5f_mpu
{

namespace
{

// SCTLR bits.
constexpr std::uint32_t sctlr_mpu = 1U << 0U;
constexpr std::uint32_t sctlr_dcache = 1U << 2U;
constexpr std::uint32_t sctlr_icache = 1U << 12U;

// Region access control (DRACR): XN [12], AP [10:8], TEX [5:3], S [2], C [1], B [0].
constexpr std::uint32_t xn = 1U << 12U;
constexpr std::uint32_t ap_full = 3U << 8U;
constexpr std::uint32_t device_shared = (0U << 3U) | (1U << 0U);                        // TEX 000, C 0, B 1
constexpr std::uint32_t normal_write_back = (1U << 3U) | (1U << 1U) | (1U << 0U);      // TEX 001, C 1, B 1: write-back, write-allocate
constexpr std::uint32_t normal_uncached = (1U << 3U);                                   // TEX 001, C 0, B 0

// Region size register: size = 2^(field + 1) bytes in [5:1], enable [0].
[[nodiscard]] constexpr std::uint32_t size_field(const unsigned log2_bytes) noexcept
{
    return (static_cast<std::uint32_t>(log2_bytes - 1U) << 1U) | 1U;
}

struct Region
{
    std::uint32_t base;
    unsigned log2_bytes;
    std::uint32_t access;
};

constexpr Region regions[] = {
    {0x0000'0000U, 32U, xn | ap_full | device_shared},
    {0x0000'0000U, 16U, ap_full | normal_uncached},     // ATCM: the TCMs are not cached anyway
    {0x4101'0000U, 15U, ap_full | normal_uncached},     // BTCM
    {0x7000'0000U, 21U, ap_full | normal_write_back},   // MSRAM
    {0x8000'0000U, 31U, ap_full | normal_write_back},   // DDR
    {0x7014'0000U, 18U, ap_full | normal_uncached},     // MSRAM shared with the A53 (the self-test's probe)
    {0x7018'0000U, 18U, ap_full | normal_uncached},     // MSRAM shared with the M4F: the modem links (links.cpp), the hand-off block (m4f_handoff.hpp)
};

constexpr unsigned dcache_sets = 256U; // 32 KiB / (4 ways * 32 bytes)
constexpr unsigned dcache_ways = 4U;

[[nodiscard]] std::uint32_t read_sctlr() noexcept
{
    std::uint32_t value = 0;
    asm volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(value));
    return value;
}

void write_sctlr(const std::uint32_t value) noexcept
{
    asm volatile("dsb\n"
                 "mcr p15, 0, %0, c1, c0, 0\n"
                 "isb"
                 :
                 : "r"(value)
                 : "memory");
}

void invalidate_dcache() noexcept
{
    asm volatile("mcr p15, 0, %0, c15, c5, 0\n" // invalidate all data cache
                 "dsb"
                 :
                 : "r"(0U)
                 : "memory");
}

void invalidate_icache() noexcept
{
    asm volatile("mcr p15, 0, %0, c7, c5, 0\n" // invalidate all instruction cache
                 "isb"
                 :
                 : "r"(0U)
                 : "memory");
}

void clean_invalidate_dcache() noexcept
{
    for (unsigned way = 0; way < dcache_ways; ++way)
    {
        for (unsigned set = 0; set < dcache_sets; ++set)
        {
            const std::uint32_t operand = (static_cast<std::uint32_t>(way) << 30U) | (static_cast<std::uint32_t>(set) << 5U);
            asm volatile("mcr p15, 0, %0, c7, c14, 2" : : "r"(operand) : "memory"); // clean and invalidate by set/way
        }
    }

    asm volatile("dsb" : : : "memory");
}

} // namespace

void enable() noexcept
{
    write_sctlr(read_sctlr() & ~(sctlr_mpu | sctlr_dcache | sctlr_icache));

    for (unsigned n = 0; n < sizeof(regions) / sizeof(regions[0]); ++n)
    {
        const Region& region = regions[n];
        asm volatile("mcr p15, 0, %0, c6, c2, 0" : : "r"(n));                              // RGNR
        asm volatile("mcr p15, 0, %0, c6, c1, 0" : : "r"(region.base));                    // DRBAR
        asm volatile("mcr p15, 0, %0, c6, c1, 4" : : "r"(region.access));                  // DRACR
        asm volatile("mcr p15, 0, %0, c6, c1, 2" : : "r"(size_field(region.log2_bytes)));  // DRSR
    }

    asm volatile("dsb\nisb" : : : "memory");
    invalidate_dcache();
    invalidate_icache();
    write_sctlr(read_sctlr() | sctlr_mpu | sctlr_dcache | sctlr_icache);
}

void data_cache_off() noexcept
{
    clean_invalidate_dcache();
    write_sctlr(read_sctlr() & ~sctlr_dcache);
    clean_invalidate_dcache();
}

void data_cache_on() noexcept
{
    invalidate_dcache();
    write_sctlr(read_sctlr() | sctlr_dcache);
}

bool data_cache_enabled() noexcept
{
    return (read_sctlr() & sctlr_dcache) != 0U;
}

} // namespace r5f_mpu

// For the FreeRTOS images' start-up code (startup_r5f.S), before .bss is
// zeroed: enable() uses no variables.
extern "C" void r5f_mpu_enable() noexcept
{
    r5f_mpu::enable();
}
