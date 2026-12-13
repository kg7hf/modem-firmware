/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The board's status LED, as seen by the core that owns it.

#pragma once

namespace hal::led
{

void set(bool on) noexcept;
void toggle() noexcept;

} // namespace hal::led
