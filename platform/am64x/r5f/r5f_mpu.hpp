/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The Cortex-R5F's MPU and caches, for the bare-metal self-test.
//
// Regions (a higher number wins where they overlap):
//
//   0  0x00000000  4 GiB    device, never executed: peripherals, the OSPI
//                           window and its FIFO, the secure proxy
//   1  0x00000000  64 KiB   ATCM (the vectors): normal, executable
//   2  0x41010000  32 KiB   BTCM: normal
//   3  0x70000000  2 MiB    MSRAM (the self-test): normal, write-back
//   4  0x80000000  2 GiB    DDR: normal, write-back
//   5  0x70140000  256 KiB  MSRAM shared with the A53: normal, uncached
//                           (the self-test's probe mailbox and image)
//   6  0x70180000  128 KiB  MSRAM shared with the M4F: normal, uncached
//                           (the transmit render mailbox, the receive links)
//
// MSRAM 0x701E0000 - 0x701FFFFF belongs to the device manager's firmware.
//
// The R5F's caches are 32 KiB each (4 ways, 32-byte lines).

#pragma once

namespace r5f_mpu
{

// Set the regions and turn on the MPU and both caches.
void enable() noexcept;

// Write back and invalidate the whole data cache, then turn it off (on is
// the opposite: invalidate, then turn on).  For tests that must reach the
// memory itself.
void data_cache_off() noexcept;
void data_cache_on() noexcept;

[[nodiscard]] bool data_cache_enabled() noexcept;

} // namespace r5f_mpu
