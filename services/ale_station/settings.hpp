/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The station's Settings record (ALE1 v1.0 section 5): its wire encoding is
// also how the station holds and stores it.
//
// A record is kept as its exact encoded bytes (Settings, not
// SettingsRecord: the revision travels beside it).  validate() checks every
// rule of section 5 on those bytes and reports field errors the way an
// Outcome carries them; a record that passed it is the only kind the station
// activates, saves or loads.
//
// Two schemas.  Schema 1 is the record of ALE1 1.0 and 1.1.  Schema 2
// (ALE1 1.2) is the same record with link_timeout_seconds:u32 after
// loss_policy: the link inactivity timeout, 0 for no timeout, else 1 to
// 3600 s.  A schema 1 record has no timeout field and means the default,
// 30 s.  The station holds and saves every record at schema 2
// (to_current_schema()); schema 1 is what a session below 1.2 sends and is
// sent (write_for_schema()), and what a card written by earlier firmware
// holds.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "ale1_wire.hpp"

namespace ale_station::settings
{

// Settings schemas.
inline constexpr std::uint16_t schema_without_link_timeout = 1;
inline constexpr std::uint16_t schema_current = 2;

// The link inactivity timeout (schema 2): 0 is no timeout.
inline constexpr std::uint32_t default_link_timeout_s = 30;
inline constexpr std::uint32_t max_link_timeout_s = 3'600;

// The schema a session of that ALE1 minor version sends and is sent.
[[nodiscard]] constexpr std::uint16_t schema_for_minor(const std::uint8_t session_minor) noexcept
{
    return (session_minor >= ale1::minor_link_timeout) ? schema_current : schema_without_link_timeout;
}

// The largest encoded Settings (section 5): 10,397 bytes at schema 1, and
// the timeout's four at schema 2.
inline constexpr std::size_t link_timeout_bytes = 4;
inline constexpr std::size_t record_max = 10'397 + link_timeout_bytes;

// The limits this station advertises in HelloInfo (FieldLimit).
inline constexpr std::uint8_t max_channels = 32;
inline constexpr std::uint8_t max_groups = 16;
inline constexpr std::uint8_t max_members = 32;

// FieldError field IDs (section 5).
namespace field
{
inline constexpr std::uint16_t whole = 0;
inline constexpr std::uint16_t schema = 1;
inline constexpr std::uint16_t profile_id = 2;
inline constexpr std::uint16_t profile_name = 3;
inline constexpr std::uint16_t own = 4;
inline constexpr std::uint16_t channels = 5;
inline constexpr std::uint16_t channel_id = 6;
inline constexpr std::uint16_t channel_name = 7;
inline constexpr std::uint16_t channel_frequency = 8;
inline constexpr std::uint16_t groups = 10;
inline constexpr std::uint16_t group_id = 11;
inline constexpr std::uint16_t group_name = 12;
inline constexpr std::uint16_t group_members = 13;
inline constexpr std::uint16_t group_dwell = 14;
inline constexpr std::uint16_t selected_group = 17;
inline constexpr std::uint16_t parked_tx = 18;
inline constexpr std::uint16_t sounding_seconds = 19;
inline constexpr std::uint16_t call_scan_seconds = 20;
inline constexpr std::uint16_t loss_policy = 23;
inline constexpr std::uint16_t scope = 26;
// ALE1 1.1: the radio setup's fields (ApplyRadio).
inline constexpr std::uint16_t radio_model = 27;
inline constexpr std::uint16_t radio_baud = 28;
inline constexpr std::uint16_t radio_stop_bits = 29;
inline constexpr std::uint16_t radio_ptt = 30;
inline constexpr std::uint16_t radio_civ_address = 31;
inline constexpr std::uint16_t radio_tuner = 32;
inline constexpr std::uint16_t radio_audio_path = 33;
// ALE1 1.2: the link inactivity timeout (Settings schema 2).
inline constexpr std::uint16_t link_timeout_seconds = 34;
} // namespace field

struct FieldError
{
    std::uint16_t field = 0;
    std::string_view element; // the channel or group ID, when there is one (points into the record)
    bool has_member = false;
    std::uint8_t member = 0;
    ale1::Status status = ale1::Status::invalid;
};

// At most eight; past that the eighth becomes field 0 / limit (section 4).
class Errors
{
public:
    void add(std::uint16_t field, ale1::Status status, std::string_view element = {}) noexcept;
    void add_member(std::uint16_t field, std::string_view element, std::uint8_t member) noexcept;

    [[nodiscard]] std::span<const FieldError> list() const noexcept { return {mList.data(), mCount}; }
    [[nodiscard]] bool empty() const noexcept { return mCount == 0U; }

private:
    [[nodiscard]] FieldError* append(std::uint16_t field, ale1::Status status, std::string_view element) noexcept;

    std::array<FieldError, 8> mList{};
    std::size_t mCount = 0;
};

// What the station uses of a valid record without decoding it again.
struct Summary
{
    std::uint8_t loss_policy = 0; // LossPolicy: 0 unconfigured, 1..3
    bool tx_preference = false;
    std::uint8_t channels = 0;
    std::uint8_t groups = 0;

    // The scan plan: the selected group's member channels, in order, and
    // its dwell.  No selected group: has_group false.
    bool has_group = false;
    std::uint8_t group = 0;
    std::uint32_t dwell_ms = 0;
    std::uint8_t members = 0;
    std::array<std::uint8_t, max_members> member_channel{}; // channel indices
    std::array<std::uint32_t, max_channels> channel_hz{};   // every channel's frequency

    // The parked TX frequency (station feature bit 0): VFO B, with split on,
    // while the scan runs on VFO A.  0: none, the radio stays simplex.
    std::uint32_t parked_tx_hz = 0;

    // The station's own address (at most 15 characters, NUL-terminated) and
    // a sounding's length (5..60 s).
    std::array<char, 16> own{};
    std::uint32_t sounding_s = 0;

    // Calls (the link station): a call's scanning length (5..60 s), whether
    // the station answers a call addressed to it, and which channels, and
    // whether the selected group, allow TX (a call or a response needs both).
    std::uint32_t call_scan_s = 0;
    bool auto_answer = false;
    std::uint32_t channel_tx = 0; // bit i: channel i allows TX
    bool group_tx = false;        // the selected group allows TX
    bool group_sounding = false;  // the selected group also allows soundings

    // A link with no ALE traffic for this long is left (the core's
    // wait-for-activity timer, A.5.5.3.5.2).  0: the timer is off.
    // validate() always sets it, to the default for a schema 1 record.  The
    // initializer is zero like every other here: the station's records are
    // placed in a zero-filled section, which takes no other initializer.
    std::uint32_t link_timeout_s = 0;

    [[nodiscard]] bool channel_allows_tx(const std::uint8_t channel) const noexcept
    {
        return has_group && group_tx && channel < 32U && (channel_tx & (1UL << channel)) != 0U;
    }

    [[nodiscard]] std::string_view own_address() const noexcept { return {own.data()}; }
};

enum class Check : std::uint8_t
{
    valid,
    malformed,     // not the grammar: truncated, bad UTF-8, a noncanonical boolean, trailing bytes
    field_errors,  // well formed, but errors lists the rules it breaks
};

// Check an encoded Settings of either schema.  summary is filled when it is
// valid; a schema 1 record's link timeout is the default.
[[nodiscard]] Check validate(std::span<const std::uint8_t> record, Errors& errors, Summary& summary) noexcept;

// The schema an encoded Settings names: its first field.  0 when the record
// is too short to have one.
[[nodiscard]] std::uint16_t schema_of(std::span<const std::uint8_t> record) noexcept;

// A record held by the station: revision 0 means none.
struct Record
{
    std::uint64_t revision = 0;
    std::size_t size = 0;
    Summary summary{};
    std::array<std::uint8_t, record_max> bytes{};

    [[nodiscard]] bool present() const noexcept { return revision != 0U; }

    // Empty it in place: never "record = {}", which builds a 10 KB
    // temporary on the caller's stack.
    void clear() noexcept
    {
        revision = 0;
        size = 0;
        summary = {};
    }
    [[nodiscard]] std::span<const std::uint8_t> encoded() const noexcept { return {bytes.data(), size}; }
};

// Bring a valid record to schema 2, the form the station holds and saves.
// A schema 1 record gains the default link timeout, which is what it meant;
// a schema 2 record is left as it is.  The summary is unchanged: validate()
// already gave a schema 1 record the default.
void to_current_schema(Record& record) noexcept;

// Write a held record (schema 2) for a session that takes `schema`.
// Schema 1 has no timeout field, so the field is left out; the record the
// station holds is not changed.
void write_for_schema(ale1::Writer& out, const Record& record, std::uint16_t schema) noexcept;

// Set a valid record's TX preference, the only field SetTransmitEnabled
// changes.  A Settings ends with tx_preference and auto_answer (booleans)
// and loss_policy (u8), then at schema 2 the link timeout (u32), with
// nothing after, so the preference is the third byte from the end at
// schema 1 and the seventh at schema 2; the record stays valid.
void set_tx_preference(Record& record, bool enabled) noexcept;

} // namespace ale_station::settings
