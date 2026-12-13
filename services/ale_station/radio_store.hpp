/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Durable storage for the station's saved radio setup
// (docs/design/radio-selection.md): two one-block slots on the board's
// settings partition, after the Settings slots.
//
// A slot is one block, committed whole:
//
//   0  "ALERADv1"   8  generation:u64   16 revision:u64
//   24 model:u16    26 baud:u32         30 stop_bits:u8   31 ptt:u8
//   32 civ_address:u8 (0 absent)        33 use_tuner:u8   34 audio_path:u8
//   36 CRC-32:u32 (of bytes 0..35)
//
// A save goes to the slot that does not hold the newest record, with the
// next generation, and is read back and compared; a torn write leaves that
// slot's CRC wrong, so load() still finds the previous record. One block is
// written in the call (a few milliseconds on the card).

#pragma once

#include <array>
#include <cstdint>

#include "link/radio_select.hpp"
#include "settings_store.hpp"

namespace ale_station
{

struct RadioRecord
{
    std::uint64_t revision = 0; // 0: none (automatic)
    radio_select::Setup setup{};

    [[nodiscard]] bool present() const noexcept { return revision != 0U; }
};

class RadioStore
{
public:
    // The first of the two blocks the store uses on device.
    static constexpr std::uint32_t first_block = 64U; // after SettingsStore's two 32-block slots

    void attach(const BlockDevice* device) noexcept;

    [[nodiscard]] bool available() const noexcept { return mDevice != nullptr; }

    // The newest complete record, or false (none, or the medium failed).
    [[nodiscard]] bool load(RadioRecord& record) noexcept;

    // Write record to the older slot and read it back.
    [[nodiscard]] bool save(const RadioRecord& record) noexcept;

private:
    [[nodiscard]] bool read_slot(std::uint32_t slot, std::uint64_t& generation, RadioRecord& record) noexcept;

    const BlockDevice* mDevice = nullptr;
    std::array<std::uint64_t, 2> mGeneration{}; // 0: the slot holds no valid record
    bool mScanned = false;
    std::array<std::uint8_t, BlockDevice::block_bytes> mBlock{};
    std::array<std::uint8_t, BlockDevice::block_bytes> mCheck{};
};

} // namespace ale_station
