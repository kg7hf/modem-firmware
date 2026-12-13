/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The mailbox a probe core (the M4F, an A53) fills for the R5F self-test
// (selftest/cores.cpp).  Plain 32-bit words, the same layout on every core.
//
//   M4F:  its DRAM, SoC 0x05040000 (local 0x00030000)
//   A53:  MSRAM 0x70150000, non-cacheable on both sides
//
// The probe writes identity first, then its DDR test and timings (in its
// own cycles), sets stage = done, and from then on keeps cycles = its cycle
// counter, which the R5F samples against the GTC to measure its clock.

#pragma once

#include <cstdint>

namespace probe
{

inline constexpr std::uint32_t magic = 0x5052'4F42U; // "PROB"

enum Stage : std::uint32_t
{
    stage_started = 1U,
    stage_identified = 2U,
    stage_done = 3U,
};

struct Mailbox
{
    std::uint32_t magic;
    std::uint32_t stage;
    std::uint32_t id;           // A53 MIDR_EL1, M4F CPUID
    std::uint32_t affinity;     // A53 MPIDR_EL1 (low word), M4F 0
    std::uint32_t level;        // A53 CurrentEL >> 2, M4F 0
    std::uint32_t ddr_address;  // SoC address of the DDR block tested
    std::uint32_t ddr_bytes;
    std::uint32_t ddr_errors;
    std::uint32_t ddr_first_bad; // offset of the first error
    std::uint32_t write_cycles; // ddr_bytes written
    std::uint32_t read_cycles;  // ddr_bytes read
    std::uint32_t copy_cycles;  // ddr_bytes / 2 copied
    std::uint32_t cycles;       // the live cycle counter (low word)
    std::uint32_t control;      // A53 SCTLR_EL3 after the MMU is on (M bit 0, C bit 2, I bit 12), M4F 0
};

} // namespace probe
