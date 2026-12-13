/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// hal::led on the DK1: the blue LED, driven by the A7 (led.c).

#include "hal/led.hpp"

extern "C"
{
#include "led.h"
}

namespace hal::led
{

void set(const bool on) noexcept
{
    vLEDSet(on ? 1U : 0U);
}

void toggle() noexcept
{
    vLEDToggle();
}

} // namespace hal::led
