/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The image's console: diagnostic text for a person at the bench.
//
// On a core with its own UART this is that UART.  On a core without one it
// is a log ring that another core relays (on the STM32MP157 the M4 writes a
// ring in shared SRAM and the A7 prints it with an "[M4]" prefix).  Either
// way a role just prints.
//
// Records do not interleave: each call writes one complete piece of text.
// Safe from tasks and before the scheduler starts; not from interrupts.

#pragma once

#include <cstdarg>
#include <string_view>

namespace hal::console
{

void write(std::string_view text) noexcept;

// printf subset: %c %s %d %u %x %X %p %%, '-' and '0' flags, field width,
// 'l' modifier.  No floating point.
[[gnu::format(printf, 1, 2)]] void print(const char* format, ...) noexcept;

void vprint(const char* format, std::va_list arguments) noexcept;

} // namespace hal::console
