/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// DDR test and memory bandwidth (ddr_test.hpp).  Built at -O2 in every
// configuration (boot/am64x/CMakeLists.txt): the rates measure the memory,
// not -O0 loop overhead.

#include "ddr_test.hpp"

#include "gtc.hpp"

namespace ddr_test
{

namespace
{

volatile std::uint32_t* word(const std::uintptr_t address) noexcept
{
    return reinterpret_cast<volatile std::uint32_t*>(address);
}

void note(Result& result, const std::uintptr_t address, const std::uint32_t expected, const std::uint32_t actual) noexcept
{
    if (result.errors++ == 0U)
    {
        result.first_address = static_cast<std::uint32_t>(address);
        result.expected = expected;
        result.actual = actual;
    }
}

// Unique for every word of the 2 GiB: multiplying by an odd constant is a
// one-to-one map on 32-bit values.
[[nodiscard]] constexpr std::uint32_t pattern(const std::uint32_t index) noexcept
{
    return index * 0x9E37'79B1U + 0x7F4A'7C15U;
}

constexpr std::uint32_t progress_every = 256U * 1024U * 1024U / 4U; // words

[[nodiscard]] std::uint64_t rate(const std::uint32_t length, const std::uint64_t ticks, const std::uint64_t gtc_hz) noexcept
{
    return ticks == 0U ? 0U : static_cast<std::uint64_t>(length) * gtc_hz / ticks;
}

} // namespace

Result data_bus() noexcept
{
    Result result{};
    volatile std::uint32_t* const cell = word(base);

    for (unsigned bit = 0; bit < 32U; ++bit)
    {
        const std::uint32_t one = 1U << bit;
        *cell = one;

        if (const std::uint32_t got = *cell; got != one)
        {
            note(result, base, one, got);
        }

        *cell = ~one;

        if (const std::uint32_t got = *cell; got != ~one)
        {
            note(result, base, ~one, got);
        }
    }

    return result;
}

Result address_bus() noexcept
{
    Result result{};

    // Offsets 0, 4, 8, ... 1 GiB, and the last word.
    auto value = [](const unsigned k) noexcept { return 0xA5A5'0000U | k; };
    *word(base) = value(0U);

    for (unsigned k = 2U; k <= 30U; ++k)
    {
        *word(base + (std::uintptr_t{1} << k)) = value(k);
    }

    const std::uintptr_t last = base + bytes - 4U;
    *word(last) = value(31U);

    if (const std::uint32_t got = *word(base); got != value(0U))
    {
        note(result, base, value(0U), got);
    }

    for (unsigned k = 2U; k <= 30U; ++k)
    {
        const std::uintptr_t address = base + (std::uintptr_t{1} << k);

        if (const std::uint32_t got = *word(address); got != value(k))
        {
            note(result, address, value(k), got);
        }
    }

    if (const std::uint32_t got = *word(last); got != value(31U))
    {
        note(result, last, value(31U), got);
    }

    return result;
}

Result sweep(const bool complement, void (*const progress)() noexcept) noexcept
{
    Result result{};
    const std::uint32_t flip = complement ? 0xFFFF'FFFFU : 0U;
    std::uint32_t* const words = reinterpret_cast<std::uint32_t*>(base);
    constexpr std::uint32_t count = bytes / 4U;

    for (std::uint32_t i = 0; i < count; ++i)
    {
        words[i] = pattern(i) ^ flip;

        if ((i + 1U) % progress_every == 0U)
        {
            progress();
        }
    }

    asm volatile("dsb" : : : "memory"); // the reads below must come from memory, not from what the compiler remembers

    for (std::uint32_t i = 0; i < count; ++i)
    {
        const std::uint32_t expected = pattern(i) ^ flip;

        if (const std::uint32_t got = words[i]; got != expected)
        {
            note(result, base + static_cast<std::uintptr_t>(i) * 4U, expected, got);
        }

        if ((i + 1U) % progress_every == 0U)
        {
            progress();
        }
    }

    return result;
}

std::uint64_t read_rate(const std::uintptr_t address, const std::uint32_t length, const std::uint64_t gtc_hz) noexcept
{
    const std::uint64_t* const words = reinterpret_cast<const std::uint64_t*>(address);
    std::uint64_t sum = 0;
    const std::uint64_t start = gtc::count();

    for (std::uint32_t i = 0; i < length / 8U; ++i)
    {
        sum += words[i];
    }

    const std::uint64_t ticks = gtc::count() - start;
    asm volatile("" : : "r"(static_cast<std::uint32_t>(sum)) : "memory"); // keep the reads
    return rate(length, ticks, gtc_hz);
}

std::uint64_t write_rate(const std::uintptr_t address, const std::uint32_t length, const std::uint64_t gtc_hz) noexcept
{
    std::uint64_t* const words = reinterpret_cast<std::uint64_t*>(address);
    const std::uint64_t start = gtc::count();

    for (std::uint32_t i = 0; i < length / 8U; ++i)
    {
        words[i] = i;
    }

    asm volatile("dsb" : : : "memory");
    return rate(length, gtc::count() - start, gtc_hz);
}

std::uint64_t copy_rate(const std::uintptr_t from, const std::uintptr_t to, const std::uint32_t length, const std::uint64_t gtc_hz) noexcept
{
    const std::uint64_t* const source = reinterpret_cast<const std::uint64_t*>(from);
    std::uint64_t* const target = reinterpret_cast<std::uint64_t*>(to);
    const std::uint64_t start = gtc::count();

    for (std::uint32_t i = 0; i < length / 8U; ++i)
    {
        target[i] = source[i];
    }

    asm volatile("dsb" : : : "memory");
    return rate(length, gtc::count() - start, gtc_hz);
}

} // namespace ddr_test
