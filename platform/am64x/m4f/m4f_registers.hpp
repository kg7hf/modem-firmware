/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Register access on the M4F.  Outside its own RAMs the M4F reaches the SoC
// only through its RAT, which R5FSS0-0 sets before releasing it
// (r5f/m4f_start.cpp):
//
//   local 0x70000000 - 0x701FFFFF -> SoC 0x70000000 (MSRAM, 1:1)
//   local 0x80000000 - 0x8FFFFFFF -> SoC 0x80000000 (DDR, 1:1)
//   local 0xA0000000 - 0xBFFFFFFF -> SoC 0x00000000 (MAIN and MCU peripherals)
//   local 0xC0000000 - 0xDFFFFFFF -> SoC 0x20000000
//
// MSRAM and DDR keep the R5F's addresses, so a pointer the R5F hands over
// (the rendered transmit audio in DDR, roles/modem/modem.cpp) is valid here.

#pragma once

#include <cstdint>

namespace m4f
{

[[nodiscard]] inline volatile std::uint32_t& reg(const std::uintptr_t address) noexcept
{
    return *reinterpret_cast<volatile std::uint32_t*>(address);
}

// The M4F's address of a SoC address below 0x40000000.
[[nodiscard]] constexpr std::uintptr_t soc(const std::uintptr_t address) noexcept
{
    return address + 0xA000'0000U;
}

// The control MMRs' write protection (TRM "Kick Protection").
inline void unlock_partition(const std::uintptr_t kick0) noexcept
{
    reg(kick0) = 0x68EF'3490U;
    reg(kick0 + 4U) = 0xD172'BC5AU;
}

} // namespace m4f
