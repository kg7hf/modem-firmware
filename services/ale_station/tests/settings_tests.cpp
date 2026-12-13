/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Host tests of the Settings record (settings.cpp), its two schemas, the
// record on the card (settings_store.cpp) and what a session of each ALE1
// minor version is told (ale1_wire.hpp, station.hpp).
//
// Schema 2 (ALE1 1.2) is schema 1 with the link inactivity timeout after
// loss_policy. The cases here cover the rules the endpoint relies on: what
// each schema's grammar takes, that the station's held form is schema 2 with
// a schema 1 record's timeout at the default, that a session below 1.2 is
// sent schema 1, and that a record saved by earlier firmware loads with the
// default while a saved 0 stays 0.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ale1_wire.hpp"
#include "settings.hpp"
#include "settings_store.hpp"
#include "station.hpp"

namespace
{

namespace settings = ale_station::settings;
using ale_station::BlockDevice;
using ale_station::SettingsStore;
using settings::Check;

// What the encoder below writes. The defaults are a small valid record.
struct Plan
{
    std::uint16_t schema = settings::schema_current;
    std::size_t channels = 2;
    std::size_t groups = 1;
    bool longest = false; // every ID, name and member list at its longest
    bool tx_preference = true;
    bool group_sounding = true;
    std::uint8_t selected_group = 0;
    std::uint8_t loss_policy = 1;
    std::uint32_t link_timeout_s = settings::default_link_timeout_s;
    // Whether the timeout field is written. Unset: schema 2 writes it and any
    // other schema does not, which is the grammar.
    std::optional<bool> timeout_field{};
};

// "C07" or, at its longest, the same padded to `size` characters.
std::string label(const char prefix, const std::size_t index, const std::size_t size, const bool longest)
{
    std::string text{prefix};
    text += static_cast<char>('0' + (index / 10U));
    text += static_cast<char>('0' + (index % 10U));

    if (longest)
    {
        text.resize(size, 'x');
    }

    return text;
}

std::vector<std::uint8_t> encode(const Plan& plan)
{
    std::vector<std::uint8_t> buffer(settings::record_max + 16U);
    ale1::Writer out{buffer};

    out.u16(plan.schema);
    out.text(plan.longest ? std::string(63U, 'p') : std::string{"profile"});
    out.text(plan.longest ? std::string(63U, 'n') : std::string{"Profile"});
    out.text(plan.longest ? std::string_view{"ABCDEFGHIJKLMNO"} : std::string_view{"KG7HF"});

    out.u8(static_cast<std::uint8_t>(plan.channels));

    for (std::size_t i = 0; i < plan.channels; ++i)
    {
        out.text(label('C', i, 63U, plan.longest));
        out.text(label('c', i, 127U, plan.longest));
        out.u64(2'000'000U + (1'000U * i));
        out.boolean(true);
    }

    out.u8(static_cast<std::uint8_t>(plan.groups));

    for (std::size_t g = 0; g < plan.groups; ++g)
    {
        const std::size_t members = plan.longest ? plan.channels : 1U;
        out.text(label('G', g, 63U, plan.longest));
        out.text(label('g', g, 127U, plan.longest));
        out.u8(static_cast<std::uint8_t>(members));

        for (std::size_t m = 0; m < members; ++m)
        {
            out.u8(static_cast<std::uint8_t>(m));
        }

        out.u32(200U);     // dwell ms
        out.boolean(true); // TX allowed
        out.boolean(g == plan.selected_group ? plan.group_sounding : !plan.group_sounding);
    }

    out.boolean(true); // a selected group
    out.u8(plan.selected_group);

    if (plan.longest)
    {
        out.boolean(true); // a parked TX frequency, on no channel
        out.u64(10'000'000U);
    }
    else
    {
        out.absent();
    }

    out.u32(5U); // sounding seconds
    out.u32(5U); // call scan seconds
    out.boolean(plan.tx_preference);
    out.boolean(true); // auto answer
    out.u8(plan.loss_policy);

    if (plan.timeout_field.value_or(plan.schema == settings::schema_current))
    {
        out.u32(plan.link_timeout_s);
    }

    REQUIRE(out.ok());
    buffer.resize(out.size());
    return buffer;
}

struct Checked
{
    Check check = Check::malformed;
    settings::Errors errors{};
    settings::Summary summary{};
};

Checked check(const std::span<const std::uint8_t> bytes)
{
    Checked result;
    result.check = settings::validate(bytes, result.errors, result.summary);
    return result;
}

// A held record with those bytes, as the endpoint stages a candidate.
std::unique_ptr<settings::Record> record_of(const std::span<const std::uint8_t> bytes, const std::uint64_t revision = 1U)
{
    auto record = std::make_unique<settings::Record>();
    const Checked checked = check(bytes);
    REQUIRE(checked.check == Check::valid);
    REQUIRE(bytes.size() <= record->bytes.size());
    record->revision = revision;
    record->size = bytes.size();
    record->summary = checked.summary;
    std::copy(bytes.begin(), bytes.end(), record->bytes.begin());
    return record;
}

std::vector<std::uint8_t> bytes_of(const settings::Record& record)
{
    const auto held = record.encoded();
    return {held.begin(), held.end()};
}

// A card in memory: 64 blocks, two slots.
std::array<std::array<std::uint8_t, BlockDevice::block_bytes>, 64> card{};

bool card_read(const std::uint32_t block, const std::span<std::uint8_t, BlockDevice::block_bytes> data) noexcept
{
    if (block >= card.size())
    {
        return false;
    }

    std::copy(card[block].begin(), card[block].end(), data.begin());
    return true;
}

bool card_write(const std::uint32_t block, const std::span<const std::uint8_t, BlockDevice::block_bytes> data) noexcept
{
    if (block >= card.size())
    {
        return false;
    }

    std::copy(data.begin(), data.end(), card[block].begin());
    return true;
}

constexpr BlockDevice card_device{static_cast<std::uint32_t>(card.size()), card_read, card_write};

void save(const settings::Record& record)
{
    SettingsStore store{&card_device};
    REQUIRE(store.begin(record));

    for (int i = 0; i < 1000; ++i)
    {
        const SettingsStore::Progress progress = store.step();
        REQUIRE(progress != SettingsStore::Progress::failed);

        if (progress == SettingsStore::Progress::done)
        {
            return;
        }
    }

    FAIL("the write did not finish");
}

// A cold boot's load, as Endpoint::load_saved() does it: the card's newest
// record, validated, then brought to the held form.
std::unique_ptr<settings::Record> load()
{
    auto record = std::make_unique<settings::Record>();
    SettingsStore store{&card_device};
    REQUIRE(store.load(*record));
    const Checked checked = check(record->encoded());
    REQUIRE(checked.check == Check::valid);
    record->summary = checked.summary;
    settings::to_current_schema(*record);
    return record;
}

} // namespace

TEST_CASE("Schema 2 carries the link timeout, and schema 1 means the default")
{
    SECTION("schema 1 has no timeout field and reads as 30 s")
    {
        const Checked checked = check(encode({.schema = settings::schema_without_link_timeout}));
        REQUIRE(checked.check == Check::valid);
        CHECK(checked.summary.link_timeout_s == 30U);
    }

    SECTION("schema 2 takes 0 and 1 to 3600 s")
    {
        const std::uint32_t seconds = GENERATE(0U, 1U, 29U, 30U, 600U, 3'600U);
        const Checked checked = check(encode({.link_timeout_s = seconds}));
        REQUIRE(checked.check == Check::valid);
        CHECK(checked.summary.link_timeout_s == seconds);
    }

    SECTION("a timeout above 3600 s is a field error of its own")
    {
        const std::uint32_t seconds = GENERATE(3'601U, 86'400U, 0xFFFF'FFFFU);
        const Checked checked = check(encode({.link_timeout_s = seconds}));
        REQUIRE(checked.check == Check::field_errors);
        REQUIRE(checked.errors.list().size() == 1U);
        CHECK(checked.errors.list()[0].field == settings::field::link_timeout_seconds);
        CHECK(checked.errors.list()[0].field == 34U); // 27 to 33 are the radio setup's
        CHECK(checked.errors.list()[0].status == ale1::Status::invalid);
    }
}

TEST_CASE("A record's length must be its schema's: no timeout is guessed or dropped")
{
    SECTION("schema 2 that stops before the timeout is truncated")
    {
        CHECK(check(encode({.timeout_field = false})).check == Check::malformed);
    }

    SECTION("schema 2 with part of the timeout is truncated")
    {
        std::vector<std::uint8_t> bytes = encode({});
        const std::size_t cut = GENERATE(1U, 2U, 3U);
        bytes.resize(bytes.size() - cut);
        CHECK(check(bytes).check == Check::malformed);
    }

    SECTION("schema 1 followed by a timeout has trailing bytes")
    {
        CHECK(check(encode({.schema = settings::schema_without_link_timeout, .link_timeout_s = 600U, .timeout_field = true})).check == Check::malformed);
    }

    SECTION("bytes after a schema 2 record are trailing bytes")
    {
        std::vector<std::uint8_t> bytes = encode({});
        bytes.push_back(0U);
        CHECK(check(bytes).check == Check::malformed);
    }

    SECTION("a schema this station does not have is unsupported")
    {
        const std::uint16_t schema = GENERATE(std::uint16_t{0}, std::uint16_t{3}, std::uint16_t{0x0201});
        const Checked checked = check(encode({.schema = schema}));
        REQUIRE(checked.check == Check::field_errors);
        REQUIRE(checked.errors.list().size() == 1U);
        CHECK(checked.errors.list()[0].field == settings::field::schema);
        CHECK(checked.errors.list()[0].status == ale1::Status::unsupported);
    }

    SECTION("schema_of() reads the first field, and 0 for a record too short to have one")
    {
        CHECK(settings::schema_of(encode({})) == 2U);
        CHECK(settings::schema_of(encode({.schema = settings::schema_without_link_timeout})) == 1U);
        const std::array<std::uint8_t, 1> one{2U};
        CHECK(settings::schema_of(one) == 0U);
        CHECK(settings::schema_of({}) == 0U);
    }
}

TEST_CASE("The largest record of each schema fits the station's record and the card's slot")
{
    const std::vector<std::uint8_t> first = encode({.schema = settings::schema_without_link_timeout, .channels = 32, .groups = 16, .longest = true});
    const std::vector<std::uint8_t> second = encode({.channels = 32, .groups = 16, .longest = true, .link_timeout_s = 3'600U});
    CHECK(first.size() == 10'397U);
    CHECK(second.size() == 10'401U);
    CHECK(second.size() == settings::record_max);
    REQUIRE(check(first).check == Check::valid);
    REQUIRE(check(second).check == Check::valid);

    // The schema 1 record grows by the timeout when it is held, to the same limit.
    const auto held = record_of(first);
    settings::to_current_schema(*held);
    CHECK(held->size == settings::record_max);
    CHECK(check(held->encoded()).check == Check::valid);

    card = {};
    const auto largest = record_of(second, 7U);
    save(*largest);
    const auto loaded = load();
    CHECK(loaded->revision == 7U);
    CHECK(bytes_of(*loaded) == second);
    CHECK(loaded->summary.link_timeout_s == 3'600U);
}

TEST_CASE("The station holds every record at schema 2")
{
    SECTION("a schema 1 record becomes the schema 2 record with the default timeout")
    {
        const auto held = record_of(encode({.schema = settings::schema_without_link_timeout}));
        settings::to_current_schema(*held);
        CHECK(bytes_of(*held) == encode({.link_timeout_s = 30U}));
        CHECK(held->summary.link_timeout_s == 30U);
    }

    SECTION("a schema 2 record is left as it is, a disabled timer included")
    {
        const std::uint32_t seconds = GENERATE(0U, 1U, 30U, 3'600U);
        const std::vector<std::uint8_t> bytes = encode({.link_timeout_s = seconds});
        const auto held = record_of(bytes);
        settings::to_current_schema(*held);
        settings::to_current_schema(*held);
        CHECK(bytes_of(*held) == bytes);
        CHECK(held->summary.link_timeout_s == seconds);
    }
}

TEST_CASE("A session below 1.2 is sent schema 1, and the held record does not change")
{
    const std::uint32_t seconds = GENERATE(0U, 30U, 600U);
    const std::vector<std::uint8_t> bytes = encode({.link_timeout_s = seconds});
    const auto held = record_of(bytes);
    std::vector<std::uint8_t> buffer(settings::record_max);

    SECTION("schema 1: the same record without the timeout field")
    {
        ale1::Writer out{buffer};
        settings::write_for_schema(out, *held, settings::schema_without_link_timeout);
        REQUIRE(out.ok());
        buffer.resize(out.size());
        CHECK(buffer == encode({.schema = settings::schema_without_link_timeout}));
        CHECK(check(buffer).check == Check::valid);
    }

    SECTION("schema 2: the held bytes")
    {
        ale1::Writer out{buffer};
        settings::write_for_schema(out, *held, settings::schema_current);
        REQUIRE(out.ok());
        buffer.resize(out.size());
        CHECK(buffer == bytes);
    }

    CHECK(bytes_of(*held) == bytes);
}

TEST_CASE("The TX preference is set in place at either schema, and the timeout is kept")
{
    SECTION("schema 2")
    {
        const std::uint32_t seconds = GENERATE(0U, 30U, 3'600U);
        const auto held = record_of(encode({.tx_preference = true, .link_timeout_s = seconds}));
        settings::set_tx_preference(*held, false);
        CHECK(bytes_of(*held) == encode({.tx_preference = false, .link_timeout_s = seconds}));
        CHECK_FALSE(held->summary.tx_preference);
        settings::set_tx_preference(*held, true);
        CHECK(bytes_of(*held) == encode({.tx_preference = true, .link_timeout_s = seconds}));
        CHECK(held->summary.tx_preference);
    }

    SECTION("schema 1, as a record is before it is brought to schema 2")
    {
        const auto held = record_of(encode({.schema = settings::schema_without_link_timeout, .tx_preference = true}));
        settings::set_tx_preference(*held, false);
        CHECK(bytes_of(*held) == encode({.schema = settings::schema_without_link_timeout, .tx_preference = false}));
    }
}

TEST_CASE("A record saved by earlier firmware loads with the default timeout, and a saved value is kept")
{
    card = {};

    SECTION("a schema 1 record on the card")
    {
        save(*record_of(encode({.schema = settings::schema_without_link_timeout}), 3U));
        const auto loaded = load();
        CHECK(loaded->revision == 3U);
        CHECK(loaded->summary.link_timeout_s == 30U);
        CHECK(bytes_of(*loaded) == encode({.link_timeout_s = 30U}));
    }

    SECTION("a schema 2 record: 0, the disabled timer, and every other value come back as saved")
    {
        const std::uint32_t seconds = GENERATE(0U, 1U, 600U, 3'600U);
        const std::vector<std::uint8_t> bytes = encode({.link_timeout_s = seconds});
        save(*record_of(bytes, 4U));
        const auto loaded = load();
        CHECK(loaded->revision == 4U);
        CHECK(loaded->summary.link_timeout_s == seconds);
        CHECK(bytes_of(*loaded) == bytes);
    }

    SECTION("a schema 1 record, then the same station saves it again at schema 2 with a new timeout")
    {
        save(*record_of(encode({.schema = settings::schema_without_link_timeout}), 3U));
        const auto first = load();
        save(*record_of(encode({.link_timeout_s = 0U}), 4U));
        const auto second = load();
        CHECK(first->summary.link_timeout_s == 30U);
        CHECK(second->revision == 4U);
        CHECK(second->summary.link_timeout_s == 0U);
    }
}

TEST_CASE("Hello selects the highest of 1.0, 1.1 and 1.2 the client's range reaches")
{
    // A client from before 1.2 asks for at most 1.0 or 1.1 and gets it.
    CHECK(ale1::select_minor(1, 0, 1, 0) == std::optional<std::uint8_t>{0});
    CHECK(ale1::select_minor(1, 0, 1, 1) == std::optional<std::uint8_t>{1});
    CHECK(ale1::select_minor(1, 1, 1, 1) == std::optional<std::uint8_t>{1});
    CHECK(ale1::select_minor(0, 0, 1, 1) == std::optional<std::uint8_t>{1});
    // A client with the link timeout.
    CHECK(ale1::select_minor(1, 0, 1, 2) == std::optional<std::uint8_t>{2});
    CHECK(ale1::select_minor(1, 2, 1, 2) == std::optional<std::uint8_t>{2});
    // A later client still gets 1.2, the highest this station has.
    CHECK(ale1::select_minor(1, 0, 1, 9) == std::optional<std::uint8_t>{2});
    CHECK(ale1::select_minor(1, 0, 2, 0) == std::optional<std::uint8_t>{2});
    // No common version, or an empty range.
    CHECK_FALSE(ale1::select_minor(1, 3, 1, 5).has_value());
    CHECK_FALSE(ale1::select_minor(2, 0, 2, 0).has_value());
    CHECK_FALSE(ale1::select_minor(0, 0, 0, 9).has_value());
    CHECK_FALSE(ale1::select_minor(1, 2, 1, 0).has_value());
    CHECK_FALSE(ale1::select_minor(1, 1, 1, 0).has_value());
}

TEST_CASE("The link timeout's feature bit, schema and cause go to a 1.2 session and to no earlier one")
{
    using ale_station::link_cause_for_minor;
    using ale_station::link_cause_inactivity;
    using ale_station::link_cause_peer_closed;

    SECTION("1.0 and 1.1: the session these versions always had")
    {
        const std::uint8_t minor = GENERATE(std::uint8_t{0}, std::uint8_t{1});
        CHECK(ale1::station_features(minor) == 0x0001U);
        CHECK(settings::schema_for_minor(minor) == 1U);
        CHECK(link_cause_for_minor(link_cause_inactivity, minor) == link_cause_peer_closed);
        CHECK(link_cause_for_minor(link_cause_peer_closed, minor) == link_cause_peer_closed);
        CHECK(link_cause_for_minor(3U, minor) == 3U);
    }

    SECTION("1.2")
    {
        CHECK(ale1::station_features(2) == 0x0011U);
        CHECK((ale1::station_features(2) & ale1::feature_link_timeout) != 0U);
        CHECK(settings::schema_for_minor(2) == 2U);
        CHECK(link_cause_for_minor(link_cause_inactivity, 2) == 8U);
        CHECK(link_cause_for_minor(link_cause_peer_closed, 2) == link_cause_peer_closed);
        CHECK(link_cause_for_minor(3U, 2) == 3U);
    }
}

TEST_CASE("The selected group's sounding permission survives validation in both schemas")
{
    Plan plan;
    plan.schema = GENERATE(settings::schema_without_link_timeout, settings::schema_current);
    plan.groups = 2;
    plan.selected_group = GENERATE(0U, 1U);
    plan.group_sounding = GENERATE(false, true);
    const Checked result = check(encode(plan));
    REQUIRE(result.check == Check::valid);
    CHECK(result.summary.group == plan.selected_group);
    CHECK(result.summary.group_sounding == plan.group_sounding);
    CHECK(result.summary.group_tx);
}
