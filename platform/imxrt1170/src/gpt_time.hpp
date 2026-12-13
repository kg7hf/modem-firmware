/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// GPT1 as the platform's microsecond counter (time_gpt.cpp).

#pragma once

namespace platform
{

// Set GPT1 counting microseconds, free-running.  The boot core (M7) calls it
// once, in hal::system::init(); the M4 only reads the counter.
void gpt_start() noexcept;

} // namespace platform
