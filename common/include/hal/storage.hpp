/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The board's settings storage: a region of 512-byte blocks that survives
// power-off. On an SD card (common/src/storage_sd.cpp) it is the settings
// file on the card's FAT or exFAT volume, or the card's "config" GPT
// partition; a board without one opens nothing.
//
// Polled and blocking: one block takes a few milliseconds. Used by the
// control role's settings store (services/ale_station/settings_store.hpp).

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace hal::storage
{

inline constexpr std::size_t block_bytes = 512;

// Called during a long open (making the settings file on a new card takes a
// second or more), so a supervised caller can show it is alive.
using KeepAlive = void (*)(void* context) noexcept;

// Bring the medium up and find the region. Its size in blocks, or 0 when
// the board has none or it cannot be reached. keep_alive, if given, is
// called at least every 100 ms of a long step.
[[nodiscard]] std::uint32_t open(KeepAlive keep_alive = nullptr, void* context = nullptr) noexcept;

// block is inside the region: 0 .. open() - 1.
[[nodiscard]] bool read(std::uint32_t block, std::span<std::uint8_t, block_bytes> data) noexcept;
[[nodiscard]] bool write(std::uint32_t block, std::span<const std::uint8_t, block_bytes> data) noexcept;

} // namespace hal::storage
