/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Register access for the bare-metal self-test: memory-mapped 32-bit
// registers at their SoC addresses (the R5F sees the SoC map 1:1).

#pragma once

#include <cstdint>

namespace selftest
{

[[nodiscard]] inline volatile std::uint32_t& reg(const std::uintptr_t address) noexcept
{
    return *reinterpret_cast<volatile std::uint32_t*>(address);
}

// Bits [high:low] of value.
[[nodiscard]] constexpr std::uint32_t field(const std::uint32_t value, const unsigned high, const unsigned low) noexcept
{
    return (value >> low) & ((1U << (high - low + 1U)) - 1U);
}

// The control MMRs' write protection: a partition takes writes once both
// of its kick registers hold their keys (TRM, "Kick Protection").
inline constexpr std::uint32_t kick0_unlock = 0x68EF'3490U;
inline constexpr std::uint32_t kick1_unlock = 0xD172'BC5AU;

inline void unlock_partition(const std::uintptr_t kick0) noexcept
{
    reg(kick0) = kick0_unlock;
    reg(kick0 + 4U) = kick1_unlock;
}

} // namespace selftest
