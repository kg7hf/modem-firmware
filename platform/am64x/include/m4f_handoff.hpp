/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The boot hand-off block between R5FSS0-0 (the boot core, which starts the
// M4F) and the M4F, as on the DK1 and the EVK (their m4_handoff.h).
//
// It sits in MSRAM at 0x701A0000, uncached on the R5F (r5f_mpu.cpp) and at
// the same address on the M4F (its RAT maps MSRAM 1:1, m4f_start.cpp).  The
// R5F clears and fills it before releasing the M4F.  Afterwards:
//
//   field               written by   read by
//   magic..boot_id       R5F          M4F    (set once before the M4F starts)
//   state, heartbeat     M4F          R5F
//   fault_pc, fault_cfsr M4F          R5F
//   log_head             M4F          R5F    (bytes ever written)
//   log_tail             R5F          M4F    (bytes ever consumed)
//   log_dropped          M4F          R5F
//
// The log is a single-producer (M4F), single-consumer (R5F) byte ring; the
// R5F prints it with an "[M4] " prefix.

#pragma once

#include <cstdint>

namespace m4f_handoff
{

inline constexpr std::uintptr_t address = 0x701A'0000U;
inline constexpr std::uint32_t magic = 0x4F48'344DU; // "M4HO"
inline constexpr std::uint32_t version = 4U;
inline constexpr std::uint32_t log_size = 16384U;    // a power of two

enum State : std::uint32_t
{
    reset = 0U,
    started = 1U,          // main() reached
    scheduler = 2U,        // the scheduler is about to start
    fault = 0xDEADU,       // a fault (fault_pc, fault_cfsr)
};

struct Block
{
    std::uint32_t magic;
    std::uint32_t version;
    std::uint32_t core_hz;      // the M4F's clock (TI-SCI)
    std::uint32_t gtc_hz;       // the GTC's rate, hal::time's reference
    std::uint32_t rti_hz;       // MCU_RTI0's functional clock, for its watchdog
    std::uint32_t uart_hz;      // MCU_UART0's functional clock, for the PC link (0: not powered)
    std::uint32_t usb_powered;  // nonzero: TI-SCI turned USB0 on, for the radio's USB host
    std::uint32_t i2c_hz;       // I2C0's functional clock, for the settings EEPROM (0: not powered)
    std::uint32_t unique_id[3]; // the chip's identity words, from the R5F
    std::uint32_t boot_id[2];   // new at each start, from the R5F
    volatile std::uint32_t state;
    volatile std::uint32_t heartbeat;
    volatile std::uint32_t fault_pc;
    volatile std::uint32_t fault_cfsr;
    volatile std::uint32_t log_head;
    volatile std::uint32_t log_tail;
    volatile std::uint32_t log_dropped;
    char log[log_size];
};

inline constexpr std::uint32_t bytes = sizeof(Block);

[[nodiscard]] inline Block& block() noexcept
{
    return *reinterpret_cast<Block*>(address);
}

} // namespace m4f_handoff
