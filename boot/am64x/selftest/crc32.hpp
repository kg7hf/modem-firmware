/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// CRC-32 (IEEE 802.3, reflected, polynomial 0xEDB88320): the value zlib's
// and Python's zlib.crc32 give, so the host can check what the board sends.

#pragma once

#include <array>
#include <cstdint>

namespace crc32
{

namespace detail
{

constexpr std::array<std::uint32_t, 256> make_table() noexcept
{
    std::array<std::uint32_t, 256> table{};

    for (std::uint32_t n = 0; n < table.size(); ++n)
    {
        std::uint32_t c = n;

        for (int k = 0; k < 8; ++k)
        {
            c = ((c & 1U) != 0U) ? (0xEDB8'8320U ^ (c >> 1U)) : (c >> 1U);
        }

        table[n] = c;
    }

    return table;
}

inline constexpr std::array<std::uint32_t, 256> table = make_table();

} // namespace detail

// Running form: start with 0, feed each byte, the result is the CRC.
class Crc
{
public:
    void add(const std::uint8_t byte) noexcept
    {
        state_ = detail::table[(state_ ^ byte) & 0xFFU] ^ (state_ >> 8U);
    }

    [[nodiscard]] std::uint32_t value() const noexcept
    {
        return ~state_;
    }

private:
    std::uint32_t state_ = 0xFFFF'FFFFU;
};

} // namespace crc32
