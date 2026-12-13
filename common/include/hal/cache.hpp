/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The data cache, for memory another bus master reads.
//
// clean() writes any cached copy of [address, address + bytes) back to
// memory, so another core or DMA master that does not snoop this core's
// caches reads what this core wrote (on the DK1: the A7 hands the M4
// rendered transmit audio in DDR).  A platform whose core runs with its data
// cache off implements it as nothing.

#pragma once

#include <cstddef>

namespace hal::cache
{

void clean(const void* address, std::size_t bytes) noexcept;

} // namespace hal::cache
