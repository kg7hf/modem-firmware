/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// USB0's xHCI as the M4F addresses it (usb0_host.cpp brings it up through
// hal::usb::prepare).  For the host driver to come.
#pragma once

#include <cstdint>

namespace usb0
{

struct Xhci
{
    std::uintptr_t capability;  // CAPLENGTH, HCSPARAMS, HCCPARAMS, DBOFF, RTSOFF
    std::uintptr_t operational; // USBCMD, USBSTS, ..., PORTSC at 0x400
    std::uintptr_t runtime;     // MFINDEX, the interrupters at 0x20
    std::uintptr_t doorbells;
};

[[nodiscard]] Xhci registers() noexcept;

// PORTSC: the bits a write keeps (everything but the write-1-to-clear
// change bits and PED, which a 1 would disable), and port power.
inline constexpr std::uint32_t portsc_preserve = 0x0E00'C3E0U;
inline constexpr std::uint32_t portsc_pp = 1U << 9U;

} // namespace usb0
