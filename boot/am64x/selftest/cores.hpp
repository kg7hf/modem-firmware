/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Starting the M4F and A53SS0-0 from the R5F, through TI-SCI, with the
// probe images the self-test carries (m4f_probe/, a53_probe/).  The steps
// follow TI's bootloader (SDK bootloader_soc.c).  Once per boot: a second
// start needs a reset first.

#pragma once

#include <cstdint>

#include "probe_mailbox.hpp"

namespace cores
{

struct Started
{
    bool ok;
    const char* failed_step; // when !ok
};

// Power the M4F with its reset held, zero its IRAM and DRAM, copy the
// probe into IRAM, map its local 0x80000000 to DDR 0x90000000 (RAT region
// 0, 256 MiB), release the reset.
[[nodiscard]] Started start_m4f() noexcept;

// Power the A53 cluster, copy the probe to MSRAM 0x70160000, set the boot
// vector there, power the core (which starts it).
[[nodiscard]] Started start_a53() noexcept;

[[nodiscard]] const volatile probe::Mailbox& m4f_mailbox() noexcept;
[[nodiscard]] const volatile probe::Mailbox& a53_mailbox() noexcept;

} // namespace cores
