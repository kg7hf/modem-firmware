/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// USB controllers, below TinyUSB.
//
// TinyUSB drives the controllers; the platform supplies its chip ports, the
// interrupt handlers (which call tusb_int_handler()) and the chip-specific
// half of tusb_config.h (tusb_platform_config.h).  What a role still needs
// is to know a controller is ready and have its interrupt set up before it
// calls tusb_init().

#pragma once

namespace hal::usb
{

enum class Port
{
    device, // to the PC
    host,   // to the radio
};

// Make the controller ready for TinyUSB: check that its PHY, clocks and
// power are up, and set its interrupt priority (TinyUSB enables the
// interrupt).  Prints what it found.  False if the controller cannot be
// used; the role then does not start that stack.
[[nodiscard]] bool prepare(Port port) noexcept;

} // namespace hal::usb
