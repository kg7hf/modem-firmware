/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The SK-AM64's OSPI NOR flash (Infineon S28HS512T, 64 MiB) on OSPI0, for
// the bare-metal self-test.
//
// Single-bit SPI (1S-1S-1S), the flash's state after reset, at a modest
// clock: the controller's command interface (STIG) for the ID, SFDP and
// status, and its memory-mapped window (FSS0 DAT REG1, 0x60000000) for
// reads with the 4-byte-address read command.  The bootloader's fast
// octal DDR mode (8D-8D-8D with PHY tuning) is TI's SBL's business.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace ospi_nor
{

inline constexpr std::uint32_t flash_bytes = 64U * 1024U * 1024U;
inline constexpr std::uint32_t block_bytes = 256U * 1024U; // the erase unit used here
inline constexpr std::uint32_t page_bytes = 256U;

// The flash's first bytes, as the CPU reads them (memory-mapped).
inline const volatile std::uint8_t* const window = reinterpret_cast<const volatile std::uint8_t*>(0x6000'0000U);

struct Id
{
    std::array<std::uint8_t, 6> bytes; // manufacturer, device (2), ID length, sector architecture, family
};

// Mux the OSPI0 pads, set the controller for 1S-1S-1S with 4-byte-address
// memory-mapped reads.  Safe to call again.
void init() noexcept;

// The controller's divider from its reference clock (2 to 32).
[[nodiscard]] unsigned clock_divider() noexcept;

[[nodiscard]] Id read_id() noexcept;

// Read SFDP bytes (the JEDEC parameter table) from address, in 8-byte steps.
void read_sfdp(std::uint32_t address, std::span<std::uint8_t> out) noexcept;

// Status register 1 (WIP is bit 0, WEL bit 1, P_ERR bit 5, E_ERR bit 6).
[[nodiscard]] std::uint8_t read_status() noexcept;

enum class Result
{
    ok,
    timeout,      // the flash stayed busy
    flash_error,  // the flash reported a program or erase error
    not_aligned,  // the address is not on the unit's boundary
};

[[nodiscard]] const char* to_string(Result result) noexcept;

// Erase the 256 KiB block at address (block-aligned), then make sure it
// reads erased: any 4 KiB sector the block erase left alone (the part's
// hybrid parameter sectors) is erased on its own.
[[nodiscard]] Result erase_block(std::uint32_t address) noexcept;

// Program one 256-byte page (page-aligned) with the 4-byte page program
// command, through the controller's indirect write.  The page must be
// erased; programming a page twice upsets the flash's 16-byte ECC units.
[[nodiscard]] Result program_page(std::uint32_t address, std::span<const std::uint8_t, page_bytes> data) noexcept;

// The S28HS512T's expected JEDEC ID (TI's SDK flash configuration).
[[nodiscard]] bool id_is_s28hs512t(const Id& id) noexcept;

} // namespace ospi_nor
