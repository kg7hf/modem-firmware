/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The transmit render's self-test (tx_selftest.hpp).

#include "tx_selftest.hpp"

#include <algorithm>
#include <cmath>
#include <span>

#include "modem/m141/words/ale_frame.hpp"

namespace modem_tx
{
namespace
{

using modem::m141::Ale2GFrame;
using modem::m141::Ale2GWordType;

constexpr const char* own_address = "TEST1";
constexpr const char* called_address = "TEST2";
constexpr std::size_t call_channels = 3U; // the scanning call's built prefix, before it is extended
constexpr std::uint32_t duration_s = 30U;

constexpr std::uint32_t fnv_offset = 2166136261U;
constexpr std::uint32_t fnv_prime = 16777619U;

[[nodiscard]] std::uint32_t fnv(std::uint32_t hash, std::uint8_t byte) noexcept
{
    return (hash ^ byte) * fnv_prime;
}

[[nodiscard]] Digest digest(std::span<const std::uint8_t> symbols, std::span<const float> samples) noexcept
{
    Digest result{.ok = true, .symbols = symbols.size(), .samples = samples.size(), .symbol_hash = fnv_offset, .sample_hash = fnv_offset};

    for (const std::uint8_t symbol : symbols)
    {
        result.symbol_hash = fnv(result.symbol_hash, symbol);
    }

    int peak = 0;

    for (const float sample : samples)
    {
        const std::int16_t value = pcm16(sample);
        const auto bits = static_cast<std::uint16_t>(value);
        result.sample_hash = fnv(result.sample_hash, static_cast<std::uint8_t>(bits & 0xFFU));
        result.sample_hash = fnv(result.sample_hash, static_cast<std::uint8_t>(bits >> 8U));
        peak = std::max(peak, value < 0 ? -static_cast<int>(value) : static_cast<int>(value));
    }

    result.peak = static_cast<std::int16_t>(peak);
    return result;
}

[[nodiscard]] Digest failed(const char* error) noexcept
{
    return Digest{.ok = false, .error = error};
}

[[nodiscard]] modem::common::Result<std::size_t> render_call(Ale2GFrame& frame, modem::m141::AleTxStorage storage) noexcept
{
    const std::size_t scanning_words = modem::m141::ale_scanning_call_words_for_channels(call_channels);

    if (const auto built = modem::m141::ale_build_individual_call(frame, called_address, own_address, scanning_words, Ale2GWordType::tis);
        !built.is_ok())
    {
        return built;
    }

    return modem::m141::render_ale_scanning_call_into(frame, scanning_words, duration_s, storage);
}

} // namespace

std::int16_t pcm16(const float sample) noexcept
{
    const float scaled = std::fmin(std::fmax(sample, -1.0F), 1.0F) * 32767.0F;
    return static_cast<std::int16_t>(std::lrintf(scaled));
}

modem::common::Result<std::size_t> render_sounding(const Ale2GWordType conclusion, const std::string_view own, const std::uint32_t seconds,
                                                   const modem::m141::AleTxStorage storage) noexcept
{
    // As modem-terminal sounds: one address, repeated to fill the duration.
    Ale2GFrame frame{};

    if (const auto built = modem::m141::ale_build_sounding(frame, conclusion, own, 1U); !built.is_ok())
    {
        return built;
    }

    const auto repetitions = modem::m141::ale_sounding_repetitions(frame, seconds);

    if (!repetitions)
    {
        return repetitions.error();
    }

    return modem::m141::render_ale_playback_into(frame, repetitions.value(), storage);
}

const char* name(Transmission transmission) noexcept
{
    return transmission == Transmission::sounding ? "sounding" : "scanning call";
}

Digest render(Transmission transmission, modem::m141::AleTxStorage storage) noexcept
{
    Ale2GFrame frame{};
    const auto rendered =
        transmission == Transmission::sounding ? render_sounding(Ale2GWordType::twas, own_address, duration_s, storage) : render_call(frame, storage);

    if (!rendered)
    {
        return failed(rendered.error().message);
    }

    const std::size_t samples = rendered.value();
    const std::size_t symbols = samples / modem::m141::ale_samples_per_symbol;
    return digest(storage.symbols.first(symbols), storage.samples.first(samples));
}

} // namespace modem_tx
