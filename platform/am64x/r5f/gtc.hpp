/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The global timebase counter (GTC0, GTC_CFG1): a free-running 64-bit
// count on the GTC clock (225 MHz under TI's bootloader; ask TI-SCI for
// the rate), the self-test's time reference.

#pragma once

#include <cstdint>

#include "registers.hpp"

namespace gtc
{

inline constexpr std::uintptr_t cfg1 = 0x00A9'0000U;
inline constexpr std::uintptr_t cntcr = cfg1 + 0x00U; // [0] enable
inline constexpr std::uintptr_t cntcv_lo = cfg1 + 0x08U;
inline constexpr std::uintptr_t cntcv_hi = cfg1 + 0x0CU;

inline void start() noexcept
{
    selftest::reg(cntcr) = selftest::reg(cntcr) | 1U;
}

[[nodiscard]] inline std::uint64_t count() noexcept
{
    std::uint32_t high = selftest::reg(cntcv_hi);
    std::uint32_t low = selftest::reg(cntcv_lo);

    while (high != selftest::reg(cntcv_hi)) // the low word wrapped between the reads
    {
        high = selftest::reg(cntcv_hi);
        low = selftest::reg(cntcv_lo);
    }

    return (static_cast<std::uint64_t>(high) << 32U) | low;
}

} // namespace gtc
