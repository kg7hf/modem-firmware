/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Durable storage for the station's saved Settings record, on a block
// device the board provides (on the DK1, the SD card's "config" GPT
// partition; see roles/control/control.cpp).
//
// Two slots of 32 blocks each.  A slot is its payload (the encoded Settings,
// blocks 1..n) and a header block 0 written last, which commits it:
//
//   0  "ALESETv1"            8  generation:u64     16  revision:u64
//   24 size:u32              28 payload CRC-32:u32  32  header CRC-32:u32 (of bytes 0..31)
//
// A write goes to the slot that does not hold the newest record, with the
// next generation, and every block is read back and compared.  An
// interrupted write leaves that slot's payload CRC wrong, so load() still
// finds the previous record in the other slot: the old or the new complete
// record survives, never a partial one (section 7).
//
// load() blocks (it runs once, at start).  A write is incremental: begin(),
// then step() from the station's service loop until it is done or failed,
// so the endpoint keeps answering heartbeats while the card programs.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "settings.hpp"

namespace ale_station
{

// CRC-32 (IEEE 802.3, reflected), continued from crc: every record on the
// card is checked with it.
[[nodiscard]] std::uint32_t crc32(std::span<const std::uint8_t> data, std::uint32_t crc = 0) noexcept;

struct BlockDevice
{
    static constexpr std::size_t block_bytes = 512;

    std::uint32_t blocks; // the region's size; block numbers are 0..blocks-1 inside it
    bool (*read)(std::uint32_t block, std::span<std::uint8_t, block_bytes> data) noexcept;
    bool (*write)(std::uint32_t block, std::span<const std::uint8_t, block_bytes> data) noexcept;
};

class SettingsStore
{
public:
    enum class Progress : std::uint8_t
    {
        idle,
        writing,
        done,
        failed,
    };

    // device may be null: the board has no settings storage.
    explicit SettingsStore(const BlockDevice* device) noexcept;

    // Use device (or none) from now on: for a store set up before the
    // board's storage was opened.
    void attach(const BlockDevice* device) noexcept;

    [[nodiscard]] bool available() const noexcept { return mDevice != nullptr; }

    // The newest complete record, or false (none, or the medium failed).
    // Only the CRCs are checked here; the caller validates the settings.
    [[nodiscard]] bool load(settings::Record& record) noexcept;

    // Start writing record, which must not change until step() reports done
    // or failed.  False when not available or a write is in progress.
    [[nodiscard]] bool begin(const settings::Record& record) noexcept;

    // Write (and read back) a few blocks.  done or failed is reported once,
    // then the store is idle again.
    [[nodiscard]] Progress step() noexcept;

private:
    static constexpr std::uint32_t slot_blocks = 32;

    struct Slot
    {
        bool valid = false;
        std::uint64_t generation = 0;
    };

    [[nodiscard]] bool read_header(std::uint32_t slot, std::uint64_t& generation, std::uint64_t& revision, std::uint32_t& size, std::uint32_t& crc) noexcept;
    [[nodiscard]] bool write_checked(std::uint32_t block) noexcept;
    void fill_block(std::uint32_t index) noexcept;

    const BlockDevice* mDevice;
    std::array<Slot, 2> mSlots{};
    bool mScanned = false;

    // The write in progress.
    const settings::Record* mRecord = nullptr;
    std::uint32_t mTarget = 0;   // slot
    std::uint32_t mNext = 0;     // the next block of the slot to write: 1..n, then 0 (the header)
    std::uint32_t mPayloadBlocks = 0;
    std::uint64_t mGeneration = 0;

    std::array<std::uint8_t, BlockDevice::block_bytes> mBlock{};
    std::array<std::uint8_t, BlockDevice::block_bytes> mCheck{};
};

} // namespace ale_station
