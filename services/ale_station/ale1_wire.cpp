/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ALE1 v1.0 wire primitives (ale1_wire.hpp).

#include "ale1_wire.hpp"

#include <algorithm>
#include <array>
#include <bit>

namespace ale1
{

namespace
{

constexpr std::array<std::uint8_t, 4> magic{0x41, 0x4C, 0x45, 0x31}; // "ALE1"

std::uint64_t load_le(const std::uint8_t* bytes, const std::size_t count) noexcept
{
    std::uint64_t value = 0;

    for (std::size_t i = count; i > 0; --i)
    {
        value = (value << 8U) | bytes[i - 1U];
    }

    return value;
}

void store_le(std::uint8_t* bytes, std::uint64_t value, const std::size_t count) noexcept
{
    for (std::size_t i = 0; i < count; ++i)
    {
        bytes[i] = static_cast<std::uint8_t>(value & 0xFFU);
        value >>= 8U;
    }
}

// Well-formed UTF-8 (shortest forms, no surrogates, at most U+10FFFF), no NUL.
bool valid_utf8(const std::span<const std::uint8_t> text) noexcept
{
    std::size_t i = 0;

    while (i < text.size())
    {
        const std::uint8_t lead = text[i];

        if (lead == 0x00U)
        {
            return false;
        }

        if (lead < 0x80U)
        {
            ++i;
            continue;
        }

        std::size_t extra = 0;
        std::uint32_t point = 0;
        std::uint32_t lowest = 0;

        if ((lead & 0xE0U) == 0xC0U)
        {
            extra = 1;
            point = lead & 0x1FU;
            lowest = 0x80;
        }
        else if ((lead & 0xF0U) == 0xE0U)
        {
            extra = 2;
            point = lead & 0x0FU;
            lowest = 0x800;
        }
        else if ((lead & 0xF8U) == 0xF0U)
        {
            extra = 3;
            point = lead & 0x07U;
            lowest = 0x10000;
        }
        else
        {
            return false;
        }

        if (i + extra >= text.size())
        {
            return false;
        }

        for (std::size_t k = 1; k <= extra; ++k)
        {
            const std::uint8_t next = text[i + k];

            if ((next & 0xC0U) != 0x80U)
            {
                return false;
            }

            point = (point << 6U) | (next & 0x3FU);
        }

        if (point < lowest || point > 0x10FFFFU || (point >= 0xD800U && point <= 0xDFFFU))
        {
            return false;
        }

        i += extra + 1U;
    }

    return true;
}

} // namespace

HeaderCheck decode_header(const std::span<const std::uint8_t, header_bytes> bytes, Header& header) noexcept
{
    if (!std::equal(magic.begin(), magic.end(), bytes.begin()))
    {
        return HeaderCheck::bad_magic;
    }

    if (bytes[4] != major || bytes[5] != minor)
    {
        return HeaderCheck::bad_version;
    }

    if (bytes[7] != 0U || bytes[10] != 0U || bytes[11] != 0U)
    {
        return HeaderCheck::bad_reserved;
    }

    header.kind = static_cast<Kind>(bytes[6]);
    header.operation = static_cast<std::uint16_t>(load_le(&bytes[8], 2));
    header.payload_bytes = static_cast<std::uint32_t>(load_le(&bytes[12], 4));
    header.session = load_le(&bytes[16], 8);
    header.id = load_le(&bytes[24], 8);
    header.boot = load_le(&bytes[32], 8);

    if (header.payload_bytes > payload_max)
    {
        return HeaderCheck::too_long;
    }

    return HeaderCheck::ok;
}

void encode_header(const Header& header, const std::span<std::uint8_t, header_bytes> bytes) noexcept
{
    std::copy(magic.begin(), magic.end(), bytes.begin());
    bytes[4] = major;
    bytes[5] = minor;
    bytes[6] = static_cast<std::uint8_t>(header.kind);
    bytes[7] = 0;
    store_le(&bytes[8], header.operation, 2);
    bytes[10] = 0;
    bytes[11] = 0;
    store_le(&bytes[12], header.payload_bytes, 4);
    store_le(&bytes[16], header.session, 8);
    store_le(&bytes[24], header.id, 8);
    store_le(&bytes[32], header.boot, 8);
}

// Writer

std::uint8_t* Writer::take(const std::size_t count) noexcept
{
    if (mFailed || count > mBuffer.size() - mUsed)
    {
        mFailed = true;
        return nullptr;
    }

    std::uint8_t* const at = mBuffer.data() + mUsed;
    mUsed += count;
    return at;
}

void Writer::u8(const std::uint8_t value) noexcept
{
    if (auto* at = take(1))
    {
        *at = value;
    }
}

void Writer::u16(const std::uint16_t value) noexcept
{
    if (auto* at = take(2))
    {
        store_le(at, value, 2);
    }
}

void Writer::u32(const std::uint32_t value) noexcept
{
    if (auto* at = take(4))
    {
        store_le(at, value, 4);
    }
}

void Writer::u64(const std::uint64_t value) noexcept
{
    if (auto* at = take(8))
    {
        store_le(at, value, 8);
    }
}

void Writer::i64(const std::int64_t value) noexcept
{
    u64(static_cast<std::uint64_t>(value));
}

void Writer::f64(const double value) noexcept
{
    u64(std::bit_cast<std::uint64_t>(value));
}

void Writer::boolean(const bool value) noexcept
{
    u8(value ? 1U : 0U);
}

void Writer::bytes(const std::span<const std::uint8_t> value) noexcept
{
    if (value.size() > 0xFFFFU)
    {
        mFailed = true;
        return;
    }

    u16(static_cast<std::uint16_t>(value.size()));

    if (auto* at = take(value.size()))
    {
        std::copy(value.begin(), value.end(), at);
    }
}

void Writer::raw(const std::span<const std::uint8_t> value) noexcept
{
    if (auto* at = take(value.size()))
    {
        std::copy(value.begin(), value.end(), at);
    }
}

void Writer::text(const std::string_view value) noexcept
{
    bytes({reinterpret_cast<const std::uint8_t*>(value.data()), value.size()});
}

void Writer::absent() noexcept
{
    u8(0);
}

std::size_t Writer::reserve(const std::size_t count) noexcept
{
    const std::size_t at = mUsed;
    static_cast<void>(take(count));
    return at;
}

void Writer::patch_u8(const std::size_t at, const std::uint8_t value) noexcept
{
    if (!mFailed && at < mUsed)
    {
        mBuffer[at] = value;
    }
}

void Writer::patch_u16(const std::size_t at, const std::uint16_t value) noexcept
{
    if (!mFailed && at + 1U < mUsed)
    {
        mBuffer[at] = static_cast<std::uint8_t>(value);
        mBuffer[at + 1U] = static_cast<std::uint8_t>(value >> 8U);
    }
}

// Reader

const std::uint8_t* Reader::take(const std::size_t count) noexcept
{
    if (mFailed || count > mPayload.size() - mUsed)
    {
        mFailed = true;
        return nullptr;
    }

    const std::uint8_t* const at = mPayload.data() + mUsed;
    mUsed += count;
    return at;
}

std::uint8_t Reader::u8() noexcept
{
    const auto* at = take(1);
    return (at != nullptr) ? *at : 0U;
}

std::uint16_t Reader::u16() noexcept
{
    const auto* at = take(2);
    return (at != nullptr) ? static_cast<std::uint16_t>(load_le(at, 2)) : 0U;
}

std::uint32_t Reader::u32() noexcept
{
    const auto* at = take(4);
    return (at != nullptr) ? static_cast<std::uint32_t>(load_le(at, 4)) : 0U;
}

std::uint64_t Reader::u64() noexcept
{
    const auto* at = take(8);
    return (at != nullptr) ? load_le(at, 8) : 0U;
}

std::int64_t Reader::i64() noexcept
{
    return static_cast<std::int64_t>(u64());
}

bool Reader::boolean() noexcept
{
    const std::uint8_t value = u8();

    if (value > 1U)
    {
        mFailed = true;
    }

    return value == 1U;
}

std::span<const std::uint8_t> Reader::bytes(const std::size_t max) noexcept
{
    const std::uint16_t length = u16();

    if (length > max)
    {
        mFailed = true;
        return {};
    }

    const auto* at = take(length);
    return (at != nullptr) ? std::span<const std::uint8_t>{at, length} : std::span<const std::uint8_t>{};
}

std::string_view Reader::text(const std::size_t max) noexcept
{
    const auto raw = bytes(max);

    if (!valid_utf8(raw))
    {
        mFailed = true;
        return {};
    }

    return {reinterpret_cast<const char*>(raw.data()), raw.size()};
}

bool Reader::present() noexcept
{
    return boolean();
}

} // namespace ale1
