/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Settings record validation (settings.hpp), section 5 of the ALE1 v1.0
// wire reference.

#include "settings.hpp"

#include <algorithm>

namespace ale_station::settings
{

using ale1::Status;

namespace
{

constexpr std::uint64_t min_hz = 1'800'000;
constexpr std::uint64_t max_hz = 54'000'000;
constexpr std::uint32_t max_dwell_ms = 60'000;
constexpr std::uint32_t min_seconds = 5;
constexpr std::uint32_t max_seconds = 60;
constexpr std::uint8_t max_loss_policy = 3;

// ID: nonempty ASCII [A-Za-z0-9_.-].
bool valid_id(const std::string_view id) noexcept
{
    return !id.empty() && std::all_of(id.begin(), id.end(), [](const char c) {
               return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
           });
}

// Name: nonempty, no U+0000..001F or U+007F, not all ASCII spaces.  The
// reader already checked the UTF-8.
bool valid_name(const std::string_view name) noexcept
{
    const bool controls = std::any_of(name.begin(), name.end(), [](const char c) {
        const auto b = static_cast<unsigned char>(c);
        return b < 0x20U || b == 0x7FU;
    });
    const bool spaces = std::all_of(name.begin(), name.end(), [](const char c) { return c == ' '; });
    return !name.empty() && !controls && !spaces;
}

// Address in settings: 1..15 ASCII [A-Z0-9].
bool valid_address(const std::string_view address) noexcept
{
    return !address.empty() && address.size() <= 15U &&
           std::all_of(address.begin(), address.end(), [](const char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); });
}

bool in_range(const std::uint32_t value, const std::uint32_t low, const std::uint32_t high) noexcept { return value >= low && value <= high; }

// The park frequency is one the group scans: a member channel's.  A member
// index that names no channel is already an error of its own.
bool parked_on_a_member(const std::uint64_t parked_hz, const std::span<const std::uint8_t> members, const std::span<const std::uint64_t> frequencies) noexcept
{
    return std::any_of(members.begin(), members.end(), [&](const std::uint8_t index) { return index < frequencies.size() && frequencies[index] == parked_hz; });
}

} // namespace

FieldError* Errors::append(const std::uint16_t field, const Status status, const std::string_view element) noexcept
{
    if (mCount < mList.size())
    {
        mList[mCount] = {field, element, false, 0, status};
        return &mList[mCount++];
    }

    mList.back() = {field::whole, {}, false, 0, Status::limit}; // more than eight
    return nullptr;
}

void Errors::add(const std::uint16_t field, const Status status, const std::string_view element) noexcept
{
    static_cast<void>(append(field, status, element));
}

void Errors::add_member(const std::uint16_t field, const std::string_view element, const std::uint8_t member) noexcept
{
    if (FieldError* error = append(field, Status::invalid, element); error != nullptr)
    {
        error->has_member = true;
        error->member = member;
    }
}

Check validate(const std::span<const std::uint8_t> record, Errors& errors, Summary& summary) noexcept
{
    ale1::Reader in{record};

    const std::uint16_t schema = in.u16();
    const std::string_view profile_id = in.text(63);
    const std::string_view profile_name = in.text(63);
    const std::string_view own = in.text(15);

    if (!in.ok())
    {
        return Check::malformed;
    }

    if (schema != schema_without_link_timeout && schema != schema_current)
    {
        errors.add(field::schema, Status::unsupported);
    }

    if (!valid_id(profile_id))
    {
        errors.add(field::profile_id, Status::invalid);
    }

    if (!valid_name(profile_name))
    {
        errors.add(field::profile_name, Status::invalid);
    }

    if (!valid_address(own))
    {
        errors.add(field::own, Status::invalid);
    }

    // Channels: unique IDs, distinct frequencies in 1.8..54 MHz.
    const std::uint8_t channel_count = in.u8();

    if (channel_count > max_channels)
    {
        return Check::malformed; // V(32, Channel)
    }

    std::array<std::string_view, max_channels> channel_ids{};
    std::array<std::uint64_t, max_channels> frequencies{};
    std::uint32_t channel_tx = 0;

    for (std::uint8_t i = 0; i < channel_count; ++i)
    {
        const std::string_view id = in.text(63);
        const std::string_view name = in.text(127);
        const std::uint64_t hz = in.u64();
        const bool channel_tx_allowed = in.boolean();

        if (channel_tx_allowed)
        {
            channel_tx |= 1UL << i;
        }

        if (!in.ok())
        {
            return Check::malformed;
        }

        const auto ids_end = channel_ids.begin() + i;
        const auto hz_end = frequencies.begin() + i;

        if (!valid_id(id) || std::find(channel_ids.begin(), ids_end, id) != ids_end)
        {
            errors.add(field::channel_id, Status::invalid, valid_id(id) ? id : std::string_view{});
        }

        if (!valid_name(name))
        {
            errors.add(field::channel_name, Status::invalid, id);
        }

        if (hz < min_hz || hz > max_hz || std::find(frequencies.begin(), hz_end, hz) != hz_end)
        {
            errors.add(field::channel_frequency, Status::invalid, id);
        }

        channel_ids[i] = id;
        frequencies[i] = hz;
    }

    // Groups: unique IDs, distinct names, members that name this record's
    // channels once each, dwell 1..60,000 ms.
    const std::uint8_t group_count = in.u8();

    if (group_count > max_groups)
    {
        return Check::malformed; // V(16, Group)
    }

    std::array<std::string_view, max_groups> group_ids{};
    std::array<std::string_view, max_groups> group_names{};
    std::array<std::array<std::uint8_t, max_members>, max_groups> group_members{}; // for the scan plan
    std::array<std::uint8_t, max_groups> group_member_count{};
    std::array<std::uint32_t, max_groups> group_dwell{};
    std::array<bool, max_groups> group_tx{};
    std::array<bool, max_groups> group_sounding{};

    for (std::uint8_t g = 0; g < group_count; ++g)
    {
        const std::string_view id = in.text(63);
        const std::string_view name = in.text(127);
        const std::uint8_t members = in.u8();

        if (!in.ok() || members > max_members)
        {
            return Check::malformed; // V(32, u8)
        }

        std::uint32_t seen = 0; // one bit per channel index

        for (std::uint8_t m = 0; m < members; ++m)
        {
            const std::uint8_t index = in.u8();

            if (index >= channel_count || (seen & (1UL << index)) != 0U)
            {
                errors.add_member(field::group_members, id, m);
            }
            else
            {
                seen |= 1UL << index;
            }

            group_members[g][m] = index;
        }

        group_member_count[g] = members;

        const std::uint32_t dwell_ms = in.u32();
        group_tx[g] = in.boolean();
        group_sounding[g] = in.boolean();

        if (!in.ok())
        {
            return Check::malformed;
        }

        const auto earlier_ids = std::span{group_ids}.first(g);
        const auto earlier_names = std::span{group_names}.first(g);

        if (!valid_id(id) || std::find(earlier_ids.begin(), earlier_ids.end(), id) != earlier_ids.end())
        {
            errors.add(field::group_id, Status::invalid, valid_id(id) ? id : std::string_view{});
        }

        if (!valid_name(name) || std::find(earlier_names.begin(), earlier_names.end(), name) != earlier_names.end())
        {
            errors.add(field::group_name, Status::invalid, id);
        }

        if (!in_range(dwell_ms, 1, max_dwell_ms))
        {
            errors.add(field::group_dwell, Status::invalid, id);
        }

        group_ids[g] = id;
        group_names[g] = name;
        group_dwell[g] = dwell_ms;
    }

    const bool has_group = in.present();
    const std::uint8_t selected = has_group ? in.u8() : 0U;

    if (has_group && selected >= group_count)
    {
        errors.add(field::selected_group, Status::invalid);
    }

    // Parked TX frequency (station feature bit 0): while the scan runs on
    // VFO A, the radio's VFO B is parked here with split on, so its transmit
    // filters are not switched on every step.  Absent: no park.  Like a
    // channel, 1.8..54 MHz, and not one of the channels the selected group
    // scans (modem-terminal's rule).
    const bool has_park = in.present();
    const std::uint64_t parked_hz = has_park ? in.u64() : 0U;

    if (has_park && (parked_hz < min_hz || parked_hz > max_hz))
    {
        errors.add(field::parked_tx, Status::invalid);
    }
    else if (has_park && has_group && selected < group_count &&
             parked_on_a_member(parked_hz, std::span{group_members[selected]}.first(group_member_count[selected]), std::span{frequencies}.first(channel_count)))
    {
        errors.add(field::parked_tx, Status::invalid);
    }

    const std::uint32_t sounding_seconds = in.u32();
    const std::uint32_t call_scan_seconds = in.u32();
    const bool tx_preference = in.boolean();
    const bool auto_answer = in.boolean();
    const std::uint8_t loss_policy = in.u8();
    // Schema 2 ends with the link timeout.  Any other schema ends here, so a
    // record that names schema 2 and stops early is truncated, and bytes
    // after a schema 1 record are trailing bytes.
    const std::uint32_t link_timeout_seconds = (schema == schema_current) ? in.u32() : default_link_timeout_s;

    if (!in.finished())
    {
        return Check::malformed;
    }

    if (!in_range(sounding_seconds, min_seconds, max_seconds))
    {
        errors.add(field::sounding_seconds, Status::invalid);
    }

    if (!in_range(call_scan_seconds, min_seconds, max_seconds))
    {
        errors.add(field::call_scan_seconds, Status::invalid);
    }

    if (loss_policy > max_loss_policy)
    {
        errors.add(field::loss_policy, Status::invalid);
    }

    if (link_timeout_seconds > max_link_timeout_s)
    {
        errors.add(field::link_timeout_seconds, Status::invalid);
    }

    if (!errors.empty())
    {
        return Check::field_errors;
    }

    summary.loss_policy = loss_policy;
    summary.tx_preference = tx_preference;
    summary.channels = channel_count;
    summary.groups = group_count;
    summary.has_group = has_group;
    summary.group = selected;
    summary.dwell_ms = has_group ? group_dwell[selected] : 0U;
    summary.members = has_group ? group_member_count[selected] : 0U;
    summary.member_channel = has_group ? group_members[selected] : std::array<std::uint8_t, max_members>{};
    summary.parked_tx_hz = static_cast<std::uint32_t>(parked_hz); // 0 or at most 54 MHz
    summary.own = {};
    std::copy(own.begin(), own.end(), summary.own.begin()); // at most 15 characters
    summary.sounding_s = sounding_seconds;
    summary.call_scan_s = call_scan_seconds;
    summary.auto_answer = auto_answer;
    summary.channel_tx = channel_tx;
    summary.group_tx = has_group && group_tx[selected];
    summary.group_sounding = has_group && group_sounding[selected];
    summary.link_timeout_s = link_timeout_seconds;

    for (std::uint8_t i = 0; i < channel_count; ++i)
    {
        summary.channel_hz[i] = static_cast<std::uint32_t>(frequencies[i]); // at most 54 MHz
    }

    return Check::valid;
}

std::uint16_t schema_of(const std::span<const std::uint8_t> record) noexcept
{
    ale1::Reader in{record};
    const std::uint16_t schema = in.u16();
    return in.ok() ? schema : 0U;
}

void to_current_schema(Record& record) noexcept
{
    if (schema_of(record.encoded()) != schema_without_link_timeout || record.size + link_timeout_bytes > record.bytes.size())
    {
        return;
    }

    // Little-endian, as the wire writes every integer.
    record.bytes[0] = static_cast<std::uint8_t>(schema_current & 0xFFU);
    record.bytes[1] = static_cast<std::uint8_t>(schema_current >> 8U);

    for (std::size_t i = 0; i < link_timeout_bytes; ++i)
    {
        record.bytes[record.size + i] = static_cast<std::uint8_t>((default_link_timeout_s >> (8U * i)) & 0xFFU);
    }

    record.size += link_timeout_bytes;
}

void write_for_schema(ale1::Writer& out, const Record& record, const std::uint16_t schema) noexcept
{
    const std::span<const std::uint8_t> held = record.encoded();
    constexpr std::size_t schema_bytes = 2;

    if (schema == schema_current || schema_of(held) != schema_current || held.size() < schema_bytes + link_timeout_bytes)
    {
        out.raw(held);
        return;
    }

    out.u16(schema_without_link_timeout);
    out.raw(held.subspan(schema_bytes, held.size() - schema_bytes - link_timeout_bytes));
}

void set_tx_preference(Record& record, const bool enabled) noexcept
{
    // tx_preference, auto_answer, loss_policy, and at schema 2 the link timeout.
    const std::size_t from_end = (schema_of(record.encoded()) == schema_current) ? 3U + link_timeout_bytes : 3U;

    if (record.size < from_end)
    {
        return;
    }

    record.bytes[record.size - from_end] = enabled ? 1U : 0U;
    record.summary.tx_preference = enabled;
}

} // namespace ale_station::settings
