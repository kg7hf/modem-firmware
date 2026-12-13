/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The SK-AM64's 2 GiB LPDDR4 (0x80000000 - 0xFFFFFFFF), tested from the
// R5F, and memory bandwidth.  Destroys everything in the DDR.
//
//   data_bus()     walking 1 and walking 0 through one 32-bit word
//   address_bus()  a distinct value at the base and at every power-of-two
//                  offset up to 1 GiB, then all read back: catches address
//                  lines stuck or shorted
//   sweep()        every word written with a value unique to its address
//                  (or its complement), then all read back
//
// The bus tests need the data cache off (r5f_mpu::data_cache_off), so the
// accesses reach the DDR; the sweep runs cached, its 2 GiB being far
// larger than the 32 KiB cache.

#pragma once

#include <cstdint>

namespace ddr_test
{

inline constexpr std::uintptr_t base = 0x8000'0000U;
inline constexpr std::uint32_t bytes = 0x8000'0000U;

struct Result
{
    std::uint32_t errors;
    std::uint32_t first_address; // valid when errors > 0
    std::uint32_t expected;
    std::uint32_t actual;
};

[[nodiscard]] Result data_bus() noexcept;
[[nodiscard]] Result address_bus() noexcept;

// progress() is called every 256 MiB of each pass.
[[nodiscard]] Result sweep(bool complement, void (*progress)() noexcept) noexcept;

// Bytes per second over [address, address + length), timed with the GTC at
// gtc_hz.  length a multiple of 64.
[[nodiscard]] std::uint64_t read_rate(std::uintptr_t address, std::uint32_t length, std::uint64_t gtc_hz) noexcept;
[[nodiscard]] std::uint64_t write_rate(std::uintptr_t address, std::uint32_t length, std::uint64_t gtc_hz) noexcept;
[[nodiscard]] std::uint64_t copy_rate(std::uintptr_t from, std::uintptr_t to, std::uint32_t length, std::uint64_t gtc_hz) noexcept;

} // namespace ddr_test
