/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The transmit render: a sounding as modem-terminal sends one, rendered with
// modem-core-full's M141 transmit render, and its self-test: one sounding
// and one scanning call, each reduced to a digest.
//
// The same code builds for the A7 (roles/modem, at start-up) and for the PC
// (tools/tx_selftest_host.cpp), so the two digests can be compared.  The
// symbols must match exactly.  The samples are compared as signed 16-bit
// PCM, the form the M4 sends; the A7's cosf (newlib) and the PC's may differ
// in the last bit of a float, which only rarely changes a 16-bit sample.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "modem/m141/modulation/ale_tx_render.hpp"
#include "modem/m141/words/ale_word.hpp"

namespace modem_tx
{

// A sounding from own_address, as modem-terminal sounds: one address
// repeated to fill duration_s (rounded up to whole repetitions), ending in
// `conclusion` (TWAS or TIS).  The samples written to the front of
// storage.samples, or why not.
[[nodiscard]] modem::common::Result<std::size_t> render_sounding(modem::m141::Ale2GWordType conclusion, std::string_view own_address,
                                                                 std::uint32_t duration_s, modem::m141::AleTxStorage storage) noexcept;

// A float sample in [-1, 1] as signed 16-bit PCM, the form the M4 sends.
[[nodiscard]] std::int16_t pcm16(float sample) noexcept;

enum class Transmission
{
    sounding,      // a 30 s sounding from TEST1, TWAS
    scanning_call, // a call from TEST1 to TEST2, 30 s scanning prefix, TIS
};

struct Digest
{
    bool ok{false};
    const char* error{""};
    std::size_t symbols{0U};
    std::size_t samples{0U};
    std::uint32_t symbol_hash{0U}; // FNV-1a over the tribit symbols
    std::uint32_t sample_hash{0U}; // FNV-1a over the samples as 16-bit PCM, little-endian
    std::int16_t peak{0};          // the largest |sample| as 16-bit PCM
};

[[nodiscard]] const char* name(Transmission transmission) noexcept;

// Render `transmission` into `storage` and digest it.
[[nodiscard]] Digest render(Transmission transmission, modem::m141::AleTxStorage storage) noexcept;

} // namespace modem_tx
