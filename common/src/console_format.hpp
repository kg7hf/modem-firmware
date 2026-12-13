/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Formatting for hal::console implementations: the printf subset the
// firmware uses, into a caller's buffer.  No heap, no floating point, no
// locale; bounded by the buffer.
//
// Supported: %c %s %d %i %u %x %X %p %%, the '-' and '0' flags, a field
// width, and the 'l', 'z' and 'h' length modifiers (ignored: int, long and
// size_t are all 32 bits on the targets).  Anything else prints '?'.

#pragma once

#include <cstdarg>
#include <cstddef>
#include <span>

namespace console_format
{

// Format into buffer and return the number of characters written.  The
// output is truncated to buffer.size() and is not NUL-terminated.
[[nodiscard]] std::size_t format(std::span<char> buffer, const char* format, std::va_list arguments) noexcept;

} // namespace console_format
