/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// USB device to the PC: TinyUSB device stack, one CDC ACM function (echo,
// for now), run by a supervised os-frameworks service (usb_pump.hpp).

#pragma once

namespace io::usb
{

// Add the device-stack service to the image's supervisor.  Call from the
// role's start(), before the scheduler starts.
void start_device() noexcept;

} // namespace io::usb
