/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The saved radio setup on a block device (radio_store.hpp).

#include "radio_store.hpp"

#include <algorithm>
#include <span>

namespace ale_station
{

namespace
{

constexpr std::array<std::uint8_t, 8> magic{'A', 'L', 'E', 'R', 'A', 'D', 'v', '1'};
constexpr std::size_t crc_at = 36;

std::uint64_t get(const std::span<const std::uint8_t> at, const std::size_t bytes) noexcept
{
    std::uint64_t value = 0;

    for (std::size_t i = 0; i < bytes; ++i)
    {
        value |= static_cast<std::uint64_t>(at[i]) << (8U * i);
    }

    return value;
}

void put(const std::span<std::uint8_t> at, const std::uint64_t value, const std::size_t bytes) noexcept
{
    for (std::size_t i = 0; i < bytes; ++i)
    {
        at[i] = static_cast<std::uint8_t>(value >> (8U * i));
    }
}

} // namespace

void RadioStore::attach(const BlockDevice* const device) noexcept
{
    mDevice = (device != nullptr && device->blocks >= first_block + 2U) ? device : nullptr;
    mScanned = false;
    mGeneration = {};
}

bool RadioStore::read_slot(const std::uint32_t slot, std::uint64_t& generation, RadioRecord& record) noexcept
{
    const std::span<std::uint8_t, BlockDevice::block_bytes> block{mBlock};

    if (!mDevice->read(first_block + slot, block) || !std::equal(magic.begin(), magic.end(), block.begin()) ||
        get(block.subspan(crc_at), 4) != crc32(std::span<const std::uint8_t>{block}.first(crc_at)))
    {
        return false;
    }

    generation = get(block.subspan(8), 8);
    record.revision = get(block.subspan(16), 8);
    record.setup.model = static_cast<std::uint16_t>(get(block.subspan(24), 2));
    record.setup.baud = static_cast<std::uint32_t>(get(block.subspan(26), 4));
    record.setup.stop_bits = block[30];
    record.setup.ptt = block[31];
    record.setup.civ_address = block[32];
    record.setup.use_tuner = block[33] != 0U;
    record.setup.audio_path = block[34];
    return generation != 0U && record.revision != 0U;
}

bool RadioStore::load(RadioRecord& record) noexcept
{
    if (mDevice == nullptr)
    {
        return false;
    }

    RadioRecord newest{};
    std::uint64_t newest_generation = 0;

    for (std::uint32_t slot = 0; slot < 2U; ++slot)
    {
        RadioRecord candidate{};
        std::uint64_t generation = 0;
        mGeneration[slot] = read_slot(slot, generation, candidate) ? generation : 0U;

        if (mGeneration[slot] > newest_generation)
        {
            newest_generation = mGeneration[slot];
            newest = candidate;
        }
    }

    mScanned = true;

    if (newest_generation == 0U)
    {
        return false;
    }

    record = newest;
    return true;
}

bool RadioStore::save(const RadioRecord& record) noexcept
{
    if (mDevice == nullptr)
    {
        return false;
    }

    if (!mScanned)
    {
        RadioRecord ignored{};
        (void)load(ignored);
    }

    const std::uint32_t target = (mGeneration[0] <= mGeneration[1]) ? 0U : 1U; // the older (or empty) slot
    const std::uint64_t generation = std::max(mGeneration[0], mGeneration[1]) + 1U;
    const std::span<std::uint8_t, BlockDevice::block_bytes> block{mBlock};

    mBlock = {};
    std::copy(magic.begin(), magic.end(), block.begin());
    put(block.subspan(8), generation, 8);
    put(block.subspan(16), record.revision, 8);
    put(block.subspan(24), record.setup.model, 2);
    put(block.subspan(26), record.setup.baud, 4);
    block[30] = record.setup.stop_bits;
    block[31] = record.setup.ptt;
    block[32] = record.setup.civ_address;
    block[33] = record.setup.use_tuner ? 1U : 0U;
    block[34] = record.setup.audio_path;
    put(block.subspan(crc_at), crc32(std::span<const std::uint8_t>{block}.first(crc_at)), 4);

    if (!mDevice->write(first_block + target, block) || !mDevice->read(first_block + target, std::span<std::uint8_t, BlockDevice::block_bytes>{mCheck}) || mCheck != mBlock)
    {
        mGeneration[target] = 0U; // whatever is there is not a record we trust
        return false;
    }

    mGeneration[target] = generation;
    return true;
}

} // namespace ale_station
