/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// MIMXRT1170-EVK: what the platform code asks of the board.

#pragma once

namespace board
{

// Route LPUART1 to GPIO_AD_24 (TX) and GPIO_AD_25 (RX): the debug probe's
// USB serial port.
void configure_console_pins() noexcept;

// The user LED (GPIO_AD_04, GPIO9 pin 3) as an output, off.
void init_led() noexcept;

// 5 V on the radio's USB port (USB_OTG2, the connector labelled 18) for the
// host, whatever the plugged-in adapter does with the ID pin.
void enable_host_vbus() noexcept;

} // namespace board
