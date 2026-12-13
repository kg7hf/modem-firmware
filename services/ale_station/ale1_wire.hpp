/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// ALE1 v1.0 wire primitives: the frame header, and bounded little-endian
// readers and writers for the field grammar.
//
// The protocol is modem-terminal's remote ALE station wire reference
// (docs/AI/design/modem.terminal.remote-ale-wire.md, section 1 grammar and
// section 2 header).  Nothing here allocates; every read and write is
// bounds-checked, and an overrun leaves the reader or writer failed rather
// than truncating.

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace ale1
{

inline constexpr std::size_t header_bytes = 40;
inline constexpr std::size_t payload_max = 16'384;
inline constexpr std::size_t frame_max = header_bytes + payload_max;

inline constexpr std::uint8_t major = 1;
inline constexpr std::uint8_t minor = 0;
// ALE1 1.1 adds the radio operations (docs/design/radio-selection.md); a
// session that negotiated 1.0 never sees them.
inline constexpr std::uint8_t minor_radio = 1;
// ALE1 1.2 adds the link inactivity timeout: Settings schema 2
// (settings.hpp), station feature bit 4 and link cause 8.  A session that
// negotiated 1.0 or 1.1 sees none of the three.
inline constexpr std::uint8_t minor_link_timeout = 2;

// Station features (HelloInfo).
inline constexpr std::uint16_t feature_parked_tx = 1U << 0U;
inline constexpr std::uint16_t feature_link_timeout = 1U << 4U;

// The minor version a Hello's range [min, max] selects: the highest this
// station speaks that the range reaches.  No value when the range is empty
// or holds no version of this station (1.0 to 1.2).
[[nodiscard]] constexpr std::optional<std::uint8_t> select_minor(const std::uint8_t min_major, const std::uint8_t min_minor, const std::uint8_t max_major, const std::uint8_t max_minor) noexcept
{
    const auto version = [](const std::uint8_t a, const std::uint8_t b) { return (static_cast<unsigned>(a) << 8U) | b; };
    const unsigned low = version(min_major, min_minor);
    const unsigned high = version(max_major, max_minor);

    if (low > high || low > version(major, minor_link_timeout) || high < version(major, minor))
    {
        return std::nullopt;
    }

    return (high >= version(major, minor_link_timeout)) ? minor_link_timeout : static_cast<std::uint8_t>(high & 0xFFU);
}

// The station features a session of that minor version is told.  The link
// timeout's bit and 1.2 go together: neither is reported without the other.
[[nodiscard]] constexpr std::uint16_t station_features(const std::uint8_t session_minor) noexcept
{
    return (session_minor >= minor_link_timeout) ? static_cast<std::uint16_t>(feature_parked_tx | feature_link_timeout) : feature_parked_tx;
}

enum class Kind : std::uint8_t
{
    request = 1,
    result = 2,
    event = 3,
    transport_ready = 4,
};

enum class Phase : std::uint8_t
{
    accepted = 1,
    rejected = 2,
    completed = 3,
    failed = 4,
    cancelled = 5,
    unknown = 6,
};

enum class Status : std::uint16_t
{
    ok = 0,
    invalid = 1,
    unsupported = 2,
    busy = 3,
    stale = 4,
    unavailable = 5,
    incompatible = 6,
    persistence_failure = 7,
    transport_failure = 8,
    station_failure = 9,
    unknown_outcome = 10,
    denied = 11,
    limit = 12,
    cancelled = 13,
    cursor_reset_required = 14,
    controller_lost = 15,
};

// Operation IDs (section 6).
namespace op
{
inline constexpr std::uint16_t hello = 0x0001;
inline constexpr std::uint16_t heartbeat = 0x0002;
inline constexpr std::uint16_t get_snapshot = 0x0003;
inline constexpr std::uint16_t get_request_result = 0x0004;
inline constexpr std::uint16_t detach = 0x0005;
inline constexpr std::uint16_t get_time = 0x0006;
inline constexpr std::uint16_t set_utc = 0x0007;
inline constexpr std::uint16_t read_settings = 0x0010;
inline constexpr std::uint16_t validate_settings = 0x0011;
inline constexpr std::uint16_t apply_settings = 0x0012;
inline constexpr std::uint16_t save_settings = 0x0013;
inline constexpr std::uint16_t set_receive_enabled = 0x0020;
inline constexpr std::uint16_t scan = 0x0021;
inline constexpr std::uint16_t set_transmit_enabled = 0x0022;
inline constexpr std::uint16_t sound = 0x0023;
inline constexpr std::uint16_t call = 0x0024;
inline constexpr std::uint16_t call_with_message = 0x0025;
inline constexpr std::uint16_t send_linked_message = 0x0026;
inline constexpr std::uint16_t unlink = 0x0027;
inline constexpr std::uint16_t stop_ale = 0x0028;
inline constexpr std::uint16_t resume_after_controller_loss = 0x0029;
inline constexpr std::uint16_t read_events = 0x0030;
inline constexpr std::uint16_t read_radio = 0x0040;  // 1.1
inline constexpr std::uint16_t apply_radio = 0x0041; // 1.1
} // namespace op

struct Header
{
    Kind kind;
    std::uint16_t operation; // or event kind; 0 for transport_ready
    std::uint32_t payload_bytes;
    std::uint64_t session;
    std::uint64_t id; // request ID, event sequence, or 0
    std::uint64_t boot;
};

enum class HeaderCheck : std::uint8_t
{
    ok,
    bad_magic,
    bad_version,  // major/minor this endpoint does not speak
    bad_reserved, // flags or reserved bytes not zero
    too_long,
};

// Decode and check the 40 header bytes.
[[nodiscard]] HeaderCheck decode_header(std::span<const std::uint8_t, header_bytes> bytes, Header& header) noexcept;

void encode_header(const Header& header, std::span<std::uint8_t, header_bytes> bytes) noexcept;

class Writer
{
public:
    explicit Writer(std::span<std::uint8_t> buffer) noexcept : mBuffer{buffer} {}

    void u8(std::uint8_t value) noexcept;
    void u16(std::uint16_t value) noexcept;
    void u32(std::uint32_t value) noexcept;
    void u64(std::uint64_t value) noexcept;
    void i64(std::int64_t value) noexcept;
    void f64(double value) noexcept; // IEEE 754 binary64, little-endian
    void boolean(bool value) noexcept;
    void bytes(std::span<const std::uint8_t> value) noexcept; // B(N): u16 length, bytes
    void text(std::string_view value) noexcept;               // T(N): u16 length, UTF-8 bytes
    void raw(std::span<const std::uint8_t> value) noexcept;   // the bytes, no length (an already-encoded record)
    void absent() noexcept;                                   // O(X) not present

    // Reserve n bytes to fill later (a count written after its items).
    [[nodiscard]] std::size_t reserve(std::size_t count) noexcept;
    void patch_u8(std::size_t at, std::uint8_t value) noexcept;
    void patch_u16(std::size_t at, std::uint16_t value) noexcept;

    [[nodiscard]] std::size_t size() const noexcept { return mUsed; }
    [[nodiscard]] bool ok() const noexcept { return !mFailed; }

private:
    [[nodiscard]] std::uint8_t* take(std::size_t count) noexcept;

    std::span<std::uint8_t> mBuffer;
    std::size_t mUsed = 0;
    bool mFailed = false;
};

class Reader
{
public:
    explicit Reader(std::span<const std::uint8_t> payload) noexcept : mPayload{payload} {}

    [[nodiscard]] std::uint8_t u8() noexcept;
    [[nodiscard]] std::uint16_t u16() noexcept;
    [[nodiscard]] std::uint32_t u32() noexcept;
    [[nodiscard]] std::uint64_t u64() noexcept;
    [[nodiscard]] std::int64_t i64() noexcept;
    [[nodiscard]] bool boolean() noexcept;                                       // fails on anything but 0 or 1
    [[nodiscard]] std::span<const std::uint8_t> bytes(std::size_t max) noexcept; // B(max)
    [[nodiscard]] std::string_view text(std::size_t max) noexcept;               // T(max), well-formed UTF-8, no NUL
    [[nodiscard]] bool present() noexcept;                                       // O(X) flag

    // The bytes not read yet (an embedded record that runs to the end).
    [[nodiscard]] std::span<const std::uint8_t> rest() const noexcept { return mPayload.subspan(mUsed); }

    // Every field read, nothing failed, nothing left over.
    [[nodiscard]] bool finished() const noexcept { return !mFailed && mUsed == mPayload.size(); }
    [[nodiscard]] bool ok() const noexcept { return !mFailed; }

private:
    [[nodiscard]] const std::uint8_t* take(std::size_t count) noexcept;

    std::span<const std::uint8_t> mPayload;
    std::size_t mUsed = 0;
    bool mFailed = false;
};

} // namespace ale1
