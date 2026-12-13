/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// TI's Vectored Interrupt Manager (VIM) on an AM64x R5F, as FreeRTOS's
// ARM_CRx_No_GIC port uses it: the port's IRQ entry calls
// vApplicationFPUSafeIRQHandler (vim.cpp), which asks the VIM for the
// active interrupt, runs its handler, clears and acknowledges it.

#pragma once

#include <cstdint>

namespace vim
{

using Handler = void (*)() noexcept;

enum class Trigger
{
    level,
    pulse,
};

// Route interrupt number (the core's INTR_IN_n) to handler as an IRQ at
// priority (0 highest, 15 lowest), and enable it.
void attach(std::uint32_t number, std::uint32_t priority, Trigger trigger, Handler handler) noexcept;

} // namespace vim
