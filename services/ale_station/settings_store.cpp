/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The saved Settings record on a block device (settings_store.hpp).

#include "settings_store.hpp"

#include <algorithm>

namespace ale_station
{

namespace
{

constexpr std::array<std::uint8_t, 8> magic{'A', 'L', 'E', 'S', 'E', 'T', 'v', '1'};
constexpr std::size_t header_crc_at = 32;
constexpr std::uint32_t blocks_per_step = 4;

std::uint32_t get32(const std::span<const std::uint8_t> at) noexcept
{
    return static_cast<std::uint32_t>(at[0]) | (static_cast<std::uint32_t>(at[1]) << 8U) | (static_cast<std::uint32_t>(at[2]) << 16U) | (static_cast<std::uint32_t>(at[3]) << 24U);
}

std::uint64_t get64(const std::span<const std::uint8_t> at) noexcept { return get32(at) | (static_cast<std::uint64_t>(get32(at.subspan(4))) << 32U); }

void put32(const std::span<std::uint8_t> at, const std::uint32_t value) noexcept
{
    for (std::size_t i = 0; i < 4U; ++i)
    {
        at[i] = static_cast<std::uint8_t>(value >> (8U * i));
    }
}

void put64(const std::span<std::uint8_t> at, const std::uint64_t value) noexcept
{
    put32(at, static_cast<std::uint32_t>(value));
    put32(at.subspan(4), static_cast<std::uint32_t>(value >> 32U));
}

std::uint32_t payload_blocks(const std::size_t size) noexcept { return static_cast<std::uint32_t>((size + BlockDevice::block_bytes - 1U) / BlockDevice::block_bytes); }

} // namespace

std::uint32_t crc32(const std::span<const std::uint8_t> data, std::uint32_t crc) noexcept
{
    crc = ~crc;

    for (const std::uint8_t byte : data)
    {
        crc ^= byte;

        for (int bit = 0; bit < 8; ++bit)
        {
            crc = (crc >> 1U) ^ (0xEDB88320UL & (0U - (crc & 1U)));
        }
    }

    return ~crc;
}

SettingsStore::SettingsStore(const BlockDevice* const device) noexcept { attach(device); }

void SettingsStore::attach(const BlockDevice* const device) noexcept
{
    mDevice = (device != nullptr && device->blocks >= 2U * slot_blocks) ? device : nullptr;
    mSlots = {};
    mScanned = false;
    mRecord = nullptr;
}

bool SettingsStore::read_header(const std::uint32_t slot, std::uint64_t& generation, std::uint64_t& revision, std::uint32_t& size, std::uint32_t& crc) noexcept
{
    if (!mDevice->read(slot * slot_blocks, mBlock))
    {
        return false;
    }

    const std::span<const std::uint8_t> block{mBlock};

    if (!std::equal(magic.begin(), magic.end(), block.begin()) || get32(block.subspan(header_crc_at)) != crc32(block.first(header_crc_at)))
    {
        return false;
    }

    generation = get64(block.subspan(8));
    revision = get64(block.subspan(16));
    size = get32(block.subspan(24));
    crc = get32(block.subspan(28));
    return revision != 0U && size != 0U && size <= settings::record_max && payload_blocks(size) < slot_blocks;
}

bool SettingsStore::load(settings::Record& record) noexcept
{
    record.clear();

    if (mDevice == nullptr)
    {
        return false;
    }

    mSlots = {};
    mScanned = true;

    struct Found
    {
        std::uint64_t generation;
        std::uint64_t revision;
        std::uint32_t size;
        std::uint32_t crc;
    };

    std::array<Found, 2> found{};

    for (std::uint32_t slot = 0; slot < 2U; ++slot)
    {
        Found& f = found[slot];
        mSlots[slot].valid = read_header(slot, f.generation, f.revision, f.size, f.crc);
        mSlots[slot].generation = mSlots[slot].valid ? f.generation : 0U;
    }

    // Newest first; fall back to the other slot if its payload is bad.
    const std::uint32_t newest = (mSlots[1].valid && (!mSlots[0].valid || mSlots[1].generation > mSlots[0].generation)) ? 1U : 0U;

    for (const std::uint32_t slot : {newest, 1U - newest})
    {
        if (!mSlots[slot].valid)
        {
            continue;
        }

        const Found& f = found[slot];
        std::uint32_t crc = 0;
        bool ok = true;

        for (std::uint32_t i = 0; ok && i < payload_blocks(f.size); ++i)
        {
            ok = mDevice->read((slot * slot_blocks) + 1U + i, mBlock);
            const std::size_t at = i * BlockDevice::block_bytes;
            const std::size_t count = std::min<std::size_t>(BlockDevice::block_bytes, f.size - at);
            std::copy_n(mBlock.begin(), count, record.bytes.begin() + static_cast<std::ptrdiff_t>(at));
            crc = crc32(std::span<const std::uint8_t>{mBlock}.first(count), crc);
        }

        if (ok && crc == f.crc)
        {
            record.revision = f.revision;
            record.size = f.size;
            return true;
        }

        mSlots[slot].valid = false; // a header without its payload: an interrupted write
    }

    record.clear();
    return false;
}

bool SettingsStore::begin(const settings::Record& record) noexcept
{
    if (mDevice == nullptr || mRecord != nullptr || !record.present() || record.size == 0U)
    {
        return false;
    }

    if (!mScanned)
    {
        // No load() yet: the headers alone say which slot to keep.
        for (std::uint32_t slot = 0; slot < 2U; ++slot)
        {
            std::uint64_t revision = 0;
            std::uint32_t size = 0;
            std::uint32_t crc = 0;
            mSlots[slot].valid = read_header(slot, mSlots[slot].generation, revision, size, crc);
        }

        mScanned = true;
    }

    // Keep the newest record; overwrite the other slot.
    const bool keep_one = mSlots[1].valid && (!mSlots[0].valid || mSlots[1].generation > mSlots[0].generation);
    const std::uint32_t keep = keep_one ? 1U : 0U;
    mTarget = mSlots[keep].valid ? 1U - keep : 0U;
    mGeneration = (mSlots[keep].valid ? mSlots[keep].generation : 0U) + 1U;
    mPayloadBlocks = payload_blocks(record.size);
    mNext = 1;
    mRecord = &record;
    mSlots[mTarget].valid = false; // being overwritten
    return true;
}

void SettingsStore::fill_block(const std::uint32_t index) noexcept
{
    mBlock.fill(0);

    if (index == 0U)
    {
        // The header, from the whole payload's CRC.
        std::copy(magic.begin(), magic.end(), mBlock.begin());
        put64(std::span{mBlock}.subspan(8), mGeneration);
        put64(std::span{mBlock}.subspan(16), mRecord->revision);
        put32(std::span{mBlock}.subspan(24), static_cast<std::uint32_t>(mRecord->size));
        put32(std::span{mBlock}.subspan(28), crc32(mRecord->encoded()));
        put32(std::span{mBlock}.subspan(header_crc_at), crc32(std::span<const std::uint8_t>{mBlock}.first(header_crc_at)));
        return;
    }

    const std::size_t at = (index - 1U) * BlockDevice::block_bytes;
    const std::size_t count = std::min<std::size_t>(BlockDevice::block_bytes, mRecord->size - at);
    std::copy_n(mRecord->bytes.begin() + static_cast<std::ptrdiff_t>(at), count, mBlock.begin());
}

bool SettingsStore::write_checked(const std::uint32_t block) noexcept
{
    return mDevice->write(block, mBlock) && mDevice->read(block, mCheck) && mCheck == mBlock;
}

SettingsStore::Progress SettingsStore::step() noexcept
{
    if (mRecord == nullptr)
    {
        return Progress::idle;
    }

    for (std::uint32_t n = 0; n < blocks_per_step; ++n)
    {
        fill_block(mNext);

        if (!write_checked((mTarget * slot_blocks) + mNext))
        {
            mRecord = nullptr;
            return Progress::failed;
        }

        if (mNext == 0U)
        {
            mSlots[mTarget] = {true, mGeneration};
            mRecord = nullptr;
            return Progress::done;
        }

        mNext = (mNext == mPayloadBlocks) ? 0U : mNext + 1U;
    }

    return Progress::writing;
}

} // namespace ale_station
