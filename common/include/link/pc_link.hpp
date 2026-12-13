/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The PC link: the byte stream to the PC application (modem-terminal).
//
// The role that owns USB (io) provides it, as a USB CDC function, and attaches
// it here; the role that talks to the PC (control) uses it.  On the SK-AM64
// the M4F's platform provides it on a UART instead (MCU_UART0, the PC's RTS
// standing in for DTR: platform/am64x/m4f/pc_link_uart.cpp).  On an image
// with no link nothing is attached, and the user does without.
//
// A transport reset is the boundary the ALE1 wire protocol needs: the PC
// driving DTR low, a USB reset, unconfiguration or removal.  Each one changes
// generation(), after the provider has dropped every byte of the old stream
// it held.  write() refuses bytes for an old generation, so nothing from
// before a reset reaches the PC after it.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace pc_link
{

struct Link
{
    // Configured by the PC and DTR high: the PC holds the port open.
    bool (*connected)() noexcept;

    // Changes on every transport reset; never zero once attached.
    std::uint32_t (*generation)() noexcept;

    // Copy received bytes into the buffer; returns the count (0 if none).
    std::size_t (*read)(std::span<std::uint8_t> buffer) noexcept;

    // Queue bytes for the PC; returns how many were taken (a prefix), 0 if
    // the generation has changed.  Never blocks.
    std::size_t (*write)(std::uint32_t generation, std::span<const std::uint8_t> bytes) noexcept;
};

// The provider, once, before the scheduler starts.
void attach(const Link& link) noexcept;

// The attached link, or nullptr.
[[nodiscard]] const Link* attached() noexcept;

} // namespace pc_link
