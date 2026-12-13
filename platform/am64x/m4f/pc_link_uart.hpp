/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The SK-AM64's PC link on MCU_UART0 (pc_link_uart.cpp).
#pragma once

#include <cstdint>

namespace pc_link_uart
{

// Pads, UART and interrupt, then pc_link::attach().  Once, before the
// scheduler (hal::system::init).  Without the UART's clock rate from the
// R5F nothing is attached.
void start() noexcept;

struct Counters
{
    std::uint32_t rx_dropped;  // bytes lost to a full receive ring
    std::uint32_t line_errors; // overrun, parity, framing, break
};

[[nodiscard]] Counters counters() noexcept;

} // namespace pc_link_uart
