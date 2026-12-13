/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Monotonic time for this core.

#pragma once

#include <cstdint>

namespace hal::time
{

// Microseconds since the platform's counter started (at boot), from one
// nondecreasing counter.  The cores of a chip read the same counter, so their
// times compare.  Bounded and lock-free: safe in critical sections and from
// interrupts.  A 64-bit count does not wrap in the life of the product.
[[nodiscard]] std::uint64_t now_us() noexcept;

} // namespace hal::time
