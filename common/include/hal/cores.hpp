/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The other cores of a multi-core chip.
//
// One core boots first and starts the others; the board decides which image
// (and so which roles) each runs.  The platform carries the secondary images
// and knows what each needs prepared before it starts (on the STM32MP157 the
// A7 powers the USB PHY and opens memory to the M4).
//
// A chip with a single core implements start_secondaries() as an immediate
// success and poll() as nothing.

#pragma once

#include "hal/result.hpp"

namespace hal::cores
{

// On the boot core.

// Prepare and start every secondary core, and wait (bounded) until each has
// reached main().  Prints what it did.  Call from a task: it may sleep.
[[nodiscard]] Result<void> start_secondaries() noexcept;

// Relay what the secondary cores have logged to this core's console, and
// report a secondary core's fault once.  Call periodically from one task.
void poll() noexcept;

// On a secondary core.

enum class State
{
    started,           // main() reached
    scheduler_running, // about to start the RTOS scheduler
};

// Tell the boot core how far start-up has got.
void report_state(State state) noexcept;

// Show the boot core this core is alive.  Call periodically.
void heartbeat() noexcept;

} // namespace hal::cores
