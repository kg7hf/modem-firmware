/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// USB host to the radio: TinyUSB host stack, run by a supervised
// os-frameworks service (usb_pump.hpp).
//
// What enumerates, and the radio's serial ports and audio, are handled by
// the radio host service (services/radio_host: usb_host_events.c and the
// radio service), which is the same code on every platform.

#pragma once

namespace io::usb
{

// Add the host-stack service to the image's supervisor.  Call after
// start_device() and after the radio service is attached (it takes the
// serial-port events), before the scheduler starts.
void start_host() noexcept;

} // namespace io::usb
