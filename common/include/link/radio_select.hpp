/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The radio select: which radio the board drives, chosen from modem-terminal
// (docs/design/radio-selection.md).
//
// The radio service (io role) owns the radio, so it provides this and
// attaches it here, as it attaches the radio tuner. The control role's ALE
// endpoint owns the saved radio setup: it reads the catalog, hands the
// service the setup in force (the saved one, or automatic, at start, then
// each one ApplyRadio saves), and reads back the binding the service made.
// The service binds nothing until it has been handed a setup.
//
// Model numbers are the ALE1 1.1 wire's: never reused.

#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace radio_select
{

inline constexpr std::uint16_t model_automatic = 0U;
inline constexpr std::uint16_t model_ic9100 = 1U;
inline constexpr std::uint16_t model_ft817 = 2U;
inline constexpr std::uint16_t model_simulator = 3U;

enum class Protocol : std::uint8_t
{
    icom_civ = 1,
    yaesu_cat = 2,
};

// Bit numbers of Model::stop_bits, Model::ptt_methods and Model::audio_paths.
inline constexpr std::uint8_t stop_bits_one = 1U << 0U;
inline constexpr std::uint8_t stop_bits_two = 1U << 1U;
inline constexpr std::uint8_t ptt_cat = 0U; // a Setup's ptt; its bit is 1 << ptt
inline constexpr std::uint8_t audio_radio = 0U; // the radio's own USB audio
inline constexpr std::uint8_t audio_data_jack = 1U; // the FT-817's DATA jack, DIG mode
inline constexpr std::uint8_t audio_mic_jack = 2U;  // the FT-817's microphone jack, USB mode

inline constexpr std::size_t max_bauds = 4U;

// A radio this firmware drives, and what can be chosen for it.
struct Model
{
    std::uint16_t id;
    const char* name;
    Protocol protocol;
    std::array<std::uint32_t, max_bauds> bauds; // 0 past the last
    std::uint32_t default_baud;
    std::uint8_t stop_bits;          // stop_bits_one | stop_bits_two
    std::uint8_t default_stop_bits;  // 1 or 2
    std::uint8_t ptt_methods;        // 1 << ptt_cat
    std::uint8_t civ_address;        // the default; 0: not CI-V
    bool tuner;                      // the station may switch its antenna tuner
    std::uint8_t audio_paths;        // 1 << audio_*
    std::uint8_t default_audio_path; // audio_*
    bool usb_auto;                   // recognised by USB identity alone (automatic binds it)
};

// The setup in force: a model, or automatic, with its choices. For
// automatic every other field is zero.
struct Setup
{
    std::uint16_t model = model_automatic;
    std::uint32_t baud = 0U;
    std::uint8_t stop_bits = 0U;  // 1 or 2
    std::uint8_t ptt = 0U;        // ptt_cat
    std::uint8_t civ_address = 0U; // 0: absent (not CI-V, or automatic)
    bool use_tuner = false;
    std::uint8_t audio_path = 0U; // audio_*

    friend bool operator==(const Setup&, const Setup&) = default;
};

enum class BindingState : std::uint8_t
{
    none = 0,     // no radio and nothing to wait for (no setup yet)
    waiting = 1,  // no device the setup accepts is attached
    bound = 2,
    refused = 3,  // a device the setup accepts is attached, and could not be used
};

struct Binding
{
    BindingState state = BindingState::none;
    std::uint16_t model = 0U; // the model bound or refused
    std::uint16_t usb_vid = 0U;
    std::uint16_t usb_pid = 0U;
    std::uint8_t port = 0U;        // the control port's serial index
    std::uint8_t radio_state = 1U; // the bound radio's control state (the wire's numbering); 1 disconnected when not bound
    std::array<char, 64> reason{}; // why waiting or refused; empty when bound
};

struct Selector
{
    // The radios this firmware drives, in model order.
    std::span<const Model> (*catalog)() noexcept;

    // Bind under setup from now on (it must be valid for the catalog). The
    // service ends the old binding through its checked unkey and binds the
    // attached devices again. Never blocks.
    void (*choose)(const Setup& setup) noexcept;

    // What the service has bound.
    Binding (*binding)() noexcept;
};

// The provider, once, before the scheduler starts.
void attach(const Selector& selector) noexcept;

// The attached selector, or nullptr (a board without a radio service).
[[nodiscard]] const Selector* attached() noexcept;

// The catalog entry for a model, or nullptr.
[[nodiscard]] inline const Model* find(std::span<const Model> catalog, const std::uint16_t id) noexcept
{
    for (const Model& model : catalog)
    {
        if (model.id == id)
        {
            return &model;
        }
    }

    return nullptr;
}

} // namespace radio_select
