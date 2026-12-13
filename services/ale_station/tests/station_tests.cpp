/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The station's calls on the PC (station.hpp, station_link.cpp): where a call
// may start, and where the scan is left when the exchange ends.
//
// The radio service and the modem core's renderer are faked here: a tune is
// confirmed at once, a render is answered when the test says so, and a
// transmission ends when the test says so. The link protocol is not faked:
// it is modem-core-full's Ale2GLinkStation on both ends, and each frame goes
// from one station to the other through the core's frame assembler, at the
// on-air word spacing, the way the core's own link tests do it.
//
// TX permission and the controller-loss hold are the endpoint's
// (Endpoint::tx_inhibit()), checked before the station's blocker for the
// Snapshot and for the command; they are not built here.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "link/radio_tuner.hpp"
#include "link/rx_shared.hpp"
#include "link/tx_render.h"
#include "modem/m141/link/link_station.hpp"
#include "modem/m141/profiles/ale_2g_profile.hpp"
#include "modem/m141/rx/frame_assembler.hpp"
#include "render_client.hpp"
#include "settings.hpp"
#include "station.hpp"
#include "tx_policy.hpp"

namespace
{

// The receive region the station watches for accepted words: none arrive.
rx_shared::Region region{};
rx_shared::AudioSamples samples{};

} // namespace

namespace rx_shared
{

Region* region() noexcept
{
    return &::region;
}

AudioSamples* samples() noexcept
{
    return &::samples;
}

} // namespace rx_shared

namespace
{

using ale_station::Hold;
using ale_station::LinkPhase;
using ale_station::ReceivePhase;
using ale_station::ScanPhase;
using ale_station::Station;
using modem::m141::Ale2GLinkAction;
using modem::m141::Ale2GLinkStation;
using modem::m141::Ale2GReceivedFrame;
namespace inhibit = ale_station::inhibit;

constexpr std::uint32_t channel_a_hz = 28'146'000;
constexpr std::uint32_t channel_b_hz = 14'109'000;
constexpr std::string_view own_address = "KG7HF1";
constexpr std::string_view peer_address = "KG7HF";
constexpr std::uint8_t scan_start = 0;
constexpr std::uint8_t scan_hold = 1;
constexpr std::uint8_t scan_resume = 2;
constexpr std::uint8_t scan_stop = 3;

// The radio service, as the station sees it through radio_tuner::Tuner.
struct Radio
{
    bool ready = true;
    bool audio = true;
    radio_tuner::Result result{};
    std::vector<std::uint32_t> tunes; // each scan step's frequency
    std::vector<std::uint32_t> keys;  // each transmission's frequency
    std::uint32_t transmit_request = 0;
    unsigned end_scans = 0;
    unsigned aborts = 0;
    bool complete_abort = true;
    // A slow radio (the FT-817 tunes for about 0.45 s): a tune is answered
    // only when the test calls finish_tune().
    bool slow = false;
    radio_tuner::Result tuning{};

    void finish_tune(const bool ok = true) noexcept
    {
        result = {tuning.request, ok, ok ? tuning.hertz : 0U};
    }
};

Radio radio;

bool radio_ready() noexcept
{
    return radio.ready;
}

bool radio_tune(const std::uint32_t request, const std::uint32_t hertz, std::uint32_t /*park_hz*/) noexcept
{
    radio.tunes.push_back(hertz);
    if (radio.slow)
    {
        radio.tuning = {request, true, hertz};
        return true;
    }
    radio.result = {request, true, hertz};
    return true;
}

bool radio_end_scan(const std::uint32_t request) noexcept
{
    ++radio.end_scans;
    radio.result = {request, true, 0U};
    return true;
}

bool radio_transmit(const std::uint32_t request, const std::uint32_t hertz, const std::int16_t* /*samples*/, std::uint32_t /*count*/) noexcept
{
    radio.keys.push_back(hertz);
    radio.transmit_request = request;
    return true;
}

// The real service unkeys and then reports the transmission failed.
void radio_abort_transmit() noexcept
{
    ++radio.aborts;
    if (radio.complete_abort)
    {
        radio.result = {radio.transmit_request, false, 0U};
    }
}

bool radio_can_transmit() noexcept
{
    return radio.audio;
}

radio_tuner::Result radio_result() noexcept
{
    return radio.result;
}

constexpr radio_tuner::Tuner tuner{radio_ready, radio_tune, radio_end_scan, radio_transmit, radio_abort_transmit, radio_can_transmit, radio_result};

// A frame as the other station hears it: its words through the core's frame
// assembler at the on-air spacing.
[[nodiscard]] Ale2GReceivedFrame heard(const std::span<const std::uint32_t> words) noexcept
{
    modem::m141::Ale2GFrameAssembler assembler{};
    std::size_t symbol = 100U;

    for (const std::uint32_t value : words)
    {
        modem::m141::Ale2GReceivedWord received{};
        received.word = value;
        received.symbol_index = symbol;
        symbol += modem::m141::ale_symbols_per_word;
        std::ignore = assembler.add(received);
    }

    std::ignore = assembler.flush();
    return assembler.completed();
}

// A station with a two-channel plan that allows TX, a fake radio and a fake
// renderer, and the clock the test advances.
struct Bench
{
    Bench() noexcept
    {
        radio = {};
        region = {};
        record.clear();
        record.revision = 1;
        ale_station::settings::Summary& p = record.summary;
        p.loss_policy = 1;
        p.tx_preference = true;
        p.channels = 2;
        p.groups = 1;
        p.has_group = true;
        p.dwell_ms = 200;
        p.members = 2;
        p.member_channel[0] = 0;
        p.member_channel[1] = 1;
        p.channel_hz[0] = channel_a_hz;
        p.channel_hz[1] = channel_b_hz;
        std::copy(own_address.begin(), own_address.end(), p.own.begin());
        p.sounding_s = 5;
        p.call_scan_s = 5;
        p.auto_answer = true;
        p.channel_tx = 0b11;
        p.group_tx = true;
        p.group_sounding = true;
        p.link_timeout_s = ale_station::settings::default_link_timeout_s; // as validate() fills it for a record that names no other
        box.magic = txrMAGIC;
        station.set_answer(true);
    }

    // One service turn, as Endpoint::service() makes it: the policy part of
    // the TX inhibit first, from the function the endpoint itself calls
    // (tx_policy.hpp), then the station. The transmit path's readiness is
    // not in it; the station reads that for itself.
    void step(const std::uint32_t ms = 10U) noexcept
    {
        now += 1000ULL * ms;
        station.set_tx_permitted(ale_station::tx_policy_inhibit(record, tx_disable_latched, save_failed, station.hold()) == inhibit::none);
        std::ignore = station.service(now);
    }

    // What the Snapshot would give as the TX inhibit at this moment.
    [[nodiscard]] std::uint16_t snapshot_tx_inhibit() const noexcept
    {
        return ale_station::tx_inhibit(ale_station::tx_policy_inhibit(record, tx_disable_latched, save_failed, station.hold()), station.transmit_ready());
    }

    [[nodiscard]] std::uint32_t now_ms() const noexcept { return static_cast<std::uint32_t>(now / 1000U); }

    // Scan start, and the first channel confirmed.
    void scan_to_first_channel()
    {
        REQUIRE(station.scan_blocker(scan_start).inhibit == inhibit::none);
        station.scan(scan_start, now);
        step();
        step();
        REQUIRE(station.scan_phase() == ScanPhase::scanning);
        REQUIRE(station.confirmed_hz() == channel_a_hz);
    }

    // Scan stop on the first channel: receive stays on, on that channel.
    void stop_on_first_channel()
    {
        scan_to_first_channel();
        station.scan(scan_stop, now);
        step();
        REQUIRE(station.scan_phase() == ScanPhase::stopped);
        REQUIRE(station.receive_phase() == ReceivePhase::receiving);
        REQUIRE(station.confirmed_hz() == channel_a_hz);
    }

    void hold_first_channel()
    {
        scan_to_first_channel();
        REQUIRE(station.scan_blocker(scan_hold).inhibit == inhibit::none);
        station.scan(scan_hold, now);
        REQUIRE(station.scan_phase() == ScanPhase::manual_hold);
    }

    [[nodiscard]] bool render_asked() const noexcept { return box.request != box.done; }

    // The words of the frame last handed to the renderer.
    [[nodiscard]] std::vector<std::uint32_t> sent_words() const { return {frame.words, frame.words + frame.count}; }

    // One leg, from the render to the unkey.
    void play_leg()
    {
        REQUIRE(render_asked());
        box.status = 0;
        box.count = 4800;
        box.samples = 0x1000; // never read: the fake radio plays nothing
        box.done = box.request;
        step(); // rendered, and handed to the radio
        REQUIRE(station.sounding());
        radio.result = {radio.transmit_request, true, 0U};
        step(); // played and unkeyed
        REQUIRE_FALSE(station.sounding());
    }

    // Let the core's reply window run out.
    void wait_for_idle_link()
    {
        for (int i = 0; i < 1200 && station.link_phase() != LinkPhase::idle; ++i)
        {
            step(100U);
        }

        REQUIRE(station.link_phase() == LinkPhase::idle);
    }

    // Call the peer and link: our call, its response, our acknowledgment.
    void link_with(Ale2GLinkStation& peer)
    {
        REQUIRE(station.call_blocker().inhibit == inhibit::none); // the endpoint admits a Call only then
        station.call(peer_address, false, now);
        play_leg();
        REQUIRE(peer.on_frame(heard(sent_words()), now_ms()).action == Ale2GLinkAction::transmit);
        station.on_frame(heard(peer.outgoing().words()), true, {}, 1U, now);
        play_leg();
        REQUIRE(station.link_phase() == LinkPhase::linked);
    }

    static inline ale_station::settings::Record record{};
    bool tx_disable_latched = false; // the endpoint's latch: SetTransmitEnabled(false)
    bool save_failed = false;        // the endpoint's: the last write failed
    TxRenderMailbox_t box{};
    TxRenderFrame_t frame{};
    ale_station::RenderClient render{&box, &frame};
    Station station{&record, &tuner, &render};
    std::uint64_t now = 1'000'000;
};

} // namespace

TEST_CASE("A stopped scan's confirmed channel takes a call, and the scan is not started or held for it")
{
    Bench b;
    b.stop_on_first_channel();
    const std::size_t tunes = radio.tunes.size();

    REQUIRE(b.station.call_blocker().inhibit == inhibit::none);
    b.station.call(peer_address, false, b.now);
    CHECK(b.station.link_phase() == LinkPhase::calling);
    CHECK(b.station.scan_phase() == ScanPhase::stopped);

    b.play_leg();
    CHECK(radio.keys == std::vector<std::uint32_t>{channel_a_hz});
    CHECK(b.station.link_phase() == LinkPhase::waiting_response);
    CHECK(b.station.scan_phase() == ScanPhase::stopped);

    // Nobody answers: the call fails on the core's own window, and the
    // station is where the operator left it.
    b.wait_for_idle_link();
    const Station::SoundOutcome outcome = b.station.take_link_outcome();
    CHECK(outcome.done);
    CHECK_FALSE(outcome.ok);
    CHECK(outcome.why == "no response to the call");
    b.step();
    CHECK(b.station.scan_phase() == ScanPhase::stopped);
    CHECK(b.station.receive_phase() == ReceivePhase::receiving);
    CHECK(b.station.confirmed_hz() == channel_a_hz);
    CHECK(radio.tunes.size() == tunes); // no scan step was taken for the call
    CHECK(b.station.idle());
    CHECK(b.station.call_blocker().inhibit == inhibit::none); // and it can call again
}

TEST_CASE("A call from a stopped scan links, unlinks and leaves the scan stopped")
{
    Bench b;
    b.stop_on_first_channel();
    const std::size_t tunes = radio.tunes.size();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());

    b.link_with(peer);
    Station::SoundOutcome outcome = b.station.take_link_outcome();
    CHECK(outcome.done);
    CHECK(outcome.ok);
    CHECK(b.station.scan_phase() == ScanPhase::stopped);
    CHECK(b.station.call_blocker().inhibit == inhibit::busy); // linked: no second call

    REQUIRE(b.station.unlink_blocker().inhibit == inhibit::none);
    b.station.unlink(b.now);
    b.play_leg();
    outcome = b.station.take_link_outcome();
    CHECK(outcome.done);
    CHECK(outcome.ok);
    CHECK(b.station.link_phase() == LinkPhase::idle);
    b.step();
    CHECK(b.station.scan_phase() == ScanPhase::stopped);
    CHECK(radio.tunes.size() == tunes);
    CHECK(radio.keys == std::vector<std::uint32_t>{channel_a_hz, channel_a_hz, channel_a_hz}); // call, acknowledgment, termination
}

TEST_CASE("A call from a stopped scan sends the frame a call from a held channel sends")
{
    std::vector<std::uint32_t> held;
    std::uint32_t held_scanning = 0;
    std::uint32_t held_kind = 0;
    std::uint32_t held_duration = 0;
    {
        Bench b;
        b.hold_first_channel();
        REQUIRE(b.station.call_blocker().inhibit == inhibit::none);
        b.station.call(peer_address, true, b.now);
        held = b.sent_words();
        held_scanning = b.frame.scanning_words;
        held_kind = b.box.kind;
        held_duration = b.box.duration_s;
    }

    Bench b;
    b.stop_on_first_channel();
    REQUIRE(b.station.call_blocker().inhibit == inhibit::none);
    b.station.call(peer_address, true, b.now);
    CHECK_FALSE(held.empty());
    CHECK(b.sent_words() == held);
    CHECK(b.frame.scanning_words == held_scanning);
    CHECK(b.box.kind == held_kind);
    CHECK(b.box.duration_s == held_duration);
}

TEST_CASE("A held channel still takes a call and is still held after it")
{
    Bench b;
    b.hold_first_channel();
    REQUIRE(b.station.call_blocker().inhibit == inhibit::none);
    b.station.call(peer_address, false, b.now);
    b.play_leg();
    b.wait_for_idle_link();
    b.step();
    CHECK(b.station.scan_phase() == ScanPhase::manual_hold);
    CHECK(b.station.scan_blocker(scan_resume).inhibit == inhibit::none);
}

TEST_CASE("No call without a confirmed channel the station is staying on")
{
    SECTION("never scanned")
    {
        Bench b;
        b.station.set_receive(true);
        CHECK(b.station.call_blocker().inhibit == inhibit::no_channel);
    }

    SECTION("scanning, not held or stopped")
    {
        Bench b;
        b.scan_to_first_channel();
        CHECK(b.station.call_blocker().inhibit == inhibit::no_channel);
    }

    SECTION("stopped while the tune was not confirmed")
    {
        Bench b;
        b.station.scan(scan_start, b.now); // tuning: nothing confirmed yet
        b.station.scan(scan_stop, b.now);
        b.step();
        CHECK(b.station.scan_phase() == ScanPhase::stopped);
        CHECK_FALSE(b.station.has_channel());
        CHECK(b.station.call_blocker().inhibit == inhibit::no_channel);
    }

    SECTION("the scan faulted, and was then stopped")
    {
        Bench b;
        b.scan_to_first_channel();
        radio.ready = false;
        b.step();
        CHECK(b.station.scan_phase() == ScanPhase::faulted);
        radio.ready = true;
        CHECK(b.station.call_blocker().inhibit == inhibit::no_channel);
        b.station.scan(scan_stop, b.now);
        CHECK(b.station.call_blocker().inhibit == inhibit::no_channel);
    }

    SECTION("StopAle: stopped with receive off")
    {
        Bench b;
        b.stop_on_first_channel();
        b.station.stop();
        CHECK(b.station.receive_phase() == ReceivePhase::stopped);
        CHECK(b.station.call_blocker().inhibit == inhibit::no_channel);
        b.station.set_receive(true); // receive back on, on that channel
        CHECK(b.station.call_blocker().inhibit == inhibit::none);
    }

    SECTION("the plan gave the channel another frequency while stopped")
    {
        Bench b;
        b.stop_on_first_channel();
        Bench::record.summary.channel_hz[0] = channel_a_hz + 1000U;
        CHECK(b.station.call_blocker().inhibit == inhibit::no_channel);
    }

    SECTION("the plan gave the group another first member while stopped")
    {
        Bench b;
        b.stop_on_first_channel();
        Bench::record.summary.member_channel[0] = 1;
        CHECK(b.station.call_blocker().inhibit == inhibit::no_channel);
    }

    SECTION("the plan lost its members while stopped")
    {
        Bench b;
        b.stop_on_first_channel();
        Bench::record.summary.members = 0;
        CHECK(b.station.call_blocker().inhibit == inhibit::no_channel);
    }
}

TEST_CASE("A stopped scan's channel is held to the gates a held channel is")
{
    Bench b;
    b.stop_on_first_channel();
    REQUIRE(b.station.call_blocker().inhibit == inhibit::none);

    SECTION("the channel does not allow TX")
    {
        Bench::record.summary.channel_tx = 0b10;
        CHECK(b.station.call_blocker().inhibit == inhibit::no_channel);
    }

    SECTION("the group does not allow TX")
    {
        Bench::record.summary.group_tx = false;
        CHECK(b.station.call_blocker().inhibit == inhibit::no_channel);
    }

    SECTION("no individual own address")
    {
        Bench::record.summary.own = {};
        CHECK(b.station.call_blocker().inhibit == inhibit::station_unconfigured);
    }

    SECTION("the radio has not confirmed receive")
    {
        radio.ready = false;
        CHECK(b.station.call_blocker().inhibit == inhibit::radio_not_ready);
    }

    SECTION("the radio's audio is not running")
    {
        radio.audio = false;
        CHECK(b.station.call_blocker().inhibit == inhibit::output_not_ready);
    }

    SECTION("the modem core's renderer is not up")
    {
        b.box.magic = 0;
        CHECK(b.station.call_blocker().inhibit == inhibit::output_not_ready);
    }
}

TEST_CASE("A call on a stopped scan's channel keeps the station busy until it ends")
{
    Bench b;
    b.stop_on_first_channel();
    CHECK(b.station.idle());
    b.station.call(peer_address, false, b.now);

    // The scan's phase says stopped, but the settings, the radio setup, a new
    // scan and receive off must all wait: the exchange holds the channel.
    CHECK(b.station.scan_phase() == ScanPhase::stopped);
    CHECK_FALSE(b.station.idle());
    CHECK(b.station.call_blocker().inhibit == inhibit::busy);
    CHECK(b.station.sound_blocker().inhibit == inhibit::busy);
    CHECK(b.station.scan_blocker(scan_start).inhibit == inhibit::busy);
    CHECK(b.station.receive_blocker(false).inhibit == inhibit::busy);

    b.play_leg(); // waiting for the response: still busy
    CHECK_FALSE(b.station.idle());
    CHECK(b.station.scan_blocker(scan_start).inhibit == inhibit::busy);
    CHECK(b.station.receive_blocker(false).inhibit == inhibit::busy);
    CHECK(radio.end_scans == 1U); // the scan's own end, before the call

    b.wait_for_idle_link();
    CHECK(b.station.idle());
    CHECK(b.station.scan_blocker(scan_start).inhibit == inhibit::none);
    CHECK(b.station.receive_blocker(false).inhibit == inhibit::none);
}

TEST_CASE("Scan stop ends a call made on a stopped scan's channel, through the unkey")
{
    Bench b;
    b.stop_on_first_channel();
    b.station.call(peer_address, false, b.now);
    REQUIRE(b.render_asked());
    b.box.status = 0;
    b.box.count = 4800;
    b.box.samples = 0x1000;
    b.box.done = b.box.request;
    b.step(); // the call is on the air
    REQUIRE(b.station.sounding());

    REQUIRE(b.station.scan_blocker(scan_stop).inhibit == inhibit::none);
    b.station.scan(scan_stop, b.now);
    CHECK(radio.aborts == 1U);
    CHECK(b.station.link_phase() == LinkPhase::idle);
    const Station::SoundOutcome outcome = b.station.take_link_outcome();
    CHECK(outcome.done);
    CHECK_FALSE(outcome.ok);
    CHECK(outcome.why == "the scan was stopped");
    CHECK(b.station.detail() == "call stopped; receiving on the last channel");

    b.step(); // the radio reports the cut transmission: unkeyed
    CHECK_FALSE(b.station.sounding());
    CHECK(b.station.scan_phase() == ScanPhase::stopped);
    CHECK(b.station.idle());
}

TEST_CASE("A controller loss holds a stopped scan's channel as it holds a held one")
{
    SECTION("policy 3 stops receive: no call, and no scan comes back that was not running")
    {
        Bench b;
        Bench::record.summary.loss_policy = 3;
        b.stop_on_first_channel();
        const std::size_t tunes = radio.tunes.size();
        std::ignore = b.station.controller_lost(b.now);
        CHECK(b.station.hold() == Hold::controller_stop);
        CHECK(b.station.call_blocker().inhibit == inhibit::no_channel); // receive is off

        REQUIRE(b.station.resume_after_loss(b.now));
        b.step();
        CHECK(b.station.scan_phase() == ScanPhase::stopped);
        CHECK(b.station.receive_phase() == ReceivePhase::receiving);
        CHECK(radio.tunes.size() == tunes);
        CHECK(b.station.call_blocker().inhibit == inhibit::none);
    }

    SECTION("policy 3 during the call ends it, and the scan stays stopped after the resume")
    {
        Bench b;
        Bench::record.summary.loss_policy = 3;
        b.stop_on_first_channel();
        const std::size_t tunes = radio.tunes.size();
        b.station.call(peer_address, false, b.now);
        b.play_leg();
        std::ignore = b.station.controller_lost(b.now);
        CHECK(b.station.link_phase() == LinkPhase::idle);
        const Station::SoundOutcome outcome = b.station.take_link_outcome();
        CHECK(outcome.done);
        CHECK_FALSE(outcome.ok);

        REQUIRE(b.station.resume_after_loss(b.now));
        b.step();
        CHECK(b.station.scan_phase() == ScanPhase::stopped); // the call was not a scan to restart
        CHECK(radio.tunes.size() == tunes);
    }

    SECTION("policy 2 during the call ends it; the endpoint then holds TX")
    {
        Bench b;
        Bench::record.summary.loss_policy = 2;
        b.stop_on_first_channel();
        b.station.call(peer_address, false, b.now);
        b.play_leg();
        std::ignore = b.station.controller_lost(b.now);
        CHECK(b.station.link_phase() == LinkPhase::idle);
        CHECK(b.station.hold() == Hold::controller_receive_only); // Endpoint::tx_inhibit() answers controller_loss
        CHECK(b.station.scan_phase() == ScanPhase::stopped);
        CHECK(b.station.receive_phase() == ReceivePhase::receiving);
    }
}

TEST_CASE("An answered call leaves the scan as it found it")
{
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());

    // The peer calls us; we respond; its acknowledgment never comes.
    const auto answer_and_time_out = [&peer](Bench& b)
    {
        REQUIRE(peer.begin_call(own_address, b.now_ms()));
        b.station.on_frame(heard(peer.outgoing().words()), true, {}, 1U, b.now);
        REQUIRE(b.station.link_phase() == LinkPhase::responding);
        b.play_leg();
        REQUIRE(b.station.link_phase() == LinkPhase::waiting_ack);
        b.wait_for_idle_link();
        b.step();
    };

    SECTION("stopped stays stopped")
    {
        Bench b;
        b.stop_on_first_channel();
        const std::size_t tunes = radio.tunes.size();
        answer_and_time_out(b);
        CHECK(b.station.scan_phase() == ScanPhase::stopped);
        CHECK(radio.tunes.size() == tunes);
        CHECK(b.station.scan_blocker(scan_resume).inhibit == inhibit::busy); // nothing is held to resume
    }

    SECTION("held stays held")
    {
        Bench b;
        b.hold_first_channel();
        answer_and_time_out(b);
        CHECK(b.station.scan_phase() == ScanPhase::manual_hold);
    }

    SECTION("a running scan is held for the exchange and resumes")
    {
        Bench b;
        b.scan_to_first_channel();
        REQUIRE(peer.begin_call(own_address, b.now_ms()));
        b.station.on_frame(heard(peer.outgoing().words()), true, {}, 1U, b.now);
        CHECK(b.station.scan_phase() == ScanPhase::manual_hold);
        b.play_leg();
        b.wait_for_idle_link();
        b.step();
        CHECK(b.station.scan_phase() == ScanPhase::scanning);
    }
}

// ---------------------------------------------------------------------------
// A directed LQA call ends its own link.
// ---------------------------------------------------------------------------

namespace
{

constexpr std::uint32_t frame_gap_ms = 5U * 392U; // five redundant words (Tlww)

// The peer's report of how it hears us, asking for ours back (KA1).
[[nodiscard]] modem::m141::Ale2GLqaReport peer_report() noexcept
{
    modem::m141::Ale2GLqaReport report{};
    report.report_requested = true;
    report.ber = 3U;
    report.sinad = 20U;
    report.multipath = 1U;
    return report;
}

// Our directed LQA call to the peer, up to the link: the call, the peer's
// response with its report, our acknowledgment with ours. The peer has read
// the acknowledgment when this returns.
void lqa_link_with(Bench& b, Ale2GLinkStation& peer)
{
    peer.set_lqa_report(peer_report());
    REQUIRE(b.station.call_blocker().inhibit == inhibit::none);
    b.station.call(peer_address, true, b.now);
    b.play_leg();
    REQUIRE(peer.on_frame(heard(b.sent_words()), b.now_ms()).action == Ale2GLinkAction::transmit);

    // The response carries the peer's report. It is delivered at once, and the
    // link is not ended on it: our acknowledgment is still owed.
    b.station.on_frame(heard(peer.outgoing().words()), true, {}, 7U, b.now);
    const ale_station::PeerReport report = b.station.take_peer_report();
    REQUIRE(report.present);
    CHECK(report.reception_sequence == 7U);
    CHECK(report.ber == 3U);
    CHECK(report.sinad == 20U);
    CHECK(report.report_requested);
    REQUIRE(b.station.link_phase() == LinkPhase::calling); // our acknowledgment
    REQUIRE(peer.on_transmit_complete(b.now_ms()).action == Ale2GLinkAction::none);

    b.play_leg();
    REQUIRE(b.station.link_phase() == LinkPhase::linked);
    REQUIRE(peer.on_frame(heard(b.sent_words()), b.now_ms()).action == Ale2GLinkAction::linked);
    CHECK(peer.has_peer_lqa_report()); // the acknowledgment carried our report: both directions measured
}

// Steps until the station asks for a frame to be rendered; the time waited.
[[nodiscard]] std::uint32_t wait_for_render(Bench& b, const std::uint32_t limit_ms)
{
    std::uint32_t waited = 0;

    while (!b.render_asked() && waited < limit_ms)
    {
        b.step();
        waited += 10U;
    }

    return waited;
}

// Everything the station recorded of the link, oldest first.
[[nodiscard]] std::vector<ale_station::LinkTransition> transitions(Bench& b)
{
    std::vector<ale_station::LinkTransition> all;

    for (ale_station::LinkTransition t = b.station.take_transition(); t.present; t = b.station.take_transition())
    {
        all.push_back(t);
    }

    return all;
}

} // namespace

TEST_CASE("A directed LQA call ends its own link after its acknowledgment and one frame gap")
{
    const bool from_stopped = GENERATE(false, true);
    Bench b;

    if (from_stopped)
    {
        b.stop_on_first_channel();
    }
    else
    {
        b.hold_first_channel();
    }

    const ScanPhase before = b.station.scan_phase();
    const std::size_t tunes = radio.tunes.size();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());

    lqa_link_with(b, peer);
    Station::SoundOutcome outcome = b.station.take_link_outcome();
    CHECK(outcome.done); // the Call completes when linked, as before
    CHECK(outcome.ok);
    CHECK(radio.keys.size() == 2U); // the call and the acknowledgment
    std::ignore = transitions(b);

    // Nothing is keyed inside the frame gap: the peer must be able to close
    // the acknowledgment before the termination starts.
    const std::uint32_t waited = wait_for_render(b, 10'000U);
    REQUIRE(b.render_asked());
    CHECK(waited >= frame_gap_ms);
    CHECK(waited < frame_gap_ms + 200U);
    CHECK(b.station.link_phase() == LinkPhase::linked); // still linked while it goes out
    CHECK(b.station.unlink_blocker().inhibit == inhibit::busy);

    // The frame is the core's termination: the one an operator's Unlink sends.
    const std::vector<std::uint32_t> termination = b.sent_words();
    Ale2GLinkStation reference;
    Ale2GLinkStation reference_peer;
    REQUIRE(reference.configure(own_address).is_ok());
    REQUIRE(reference_peer.configure(peer_address).is_ok());
    REQUIRE(reference.begin_call(peer_address, 0U));
    std::ignore = reference.on_transmit_complete(0U);
    REQUIRE(reference_peer.on_frame(heard(reference.outgoing().words()), 0U).action == Ale2GLinkAction::transmit);
    REQUIRE(reference.on_frame(heard(reference_peer.outgoing().words()), 0U).action == Ale2GLinkAction::transmit);
    REQUIRE(reference.on_transmit_complete(0U).action == Ale2GLinkAction::linked);
    REQUIRE(reference.terminate_link());
    const auto expected = reference.outgoing().words();
    CHECK(termination == std::vector<std::uint32_t>{expected.begin(), expected.end()});

    b.play_leg();
    CHECK(b.station.link_phase() == LinkPhase::idle);
    CHECK(b.station.detail() == "link ended after the LQA exchange");
    CHECK(radio.keys == std::vector<std::uint32_t>{channel_a_hz, channel_a_hz, channel_a_hz});
    CHECK_FALSE(b.station.take_link_outcome().done); // no command asked for it, so none is answered

    // The peer hears an ordinary termination and drops its link.
    std::ignore = peer.on_frame(heard(termination), b.now_ms());
    CHECK(peer.state() == modem::m141::Ale2GLinkState::idle);

    // One terminal event, ended by this station, of an exchange that asked for LQA.
    const auto after = transitions(b);
    REQUIRE(after.size() == 1U);
    CHECK(after[0].old_phase == LinkPhase::linked);
    CHECK(after[0].new_phase == LinkPhase::idle);
    CHECK(after[0].terminal);
    CHECK(after[0].cause == 7U); // local_unlink
    CHECK(after[0].status == 0U);
    CHECK(after[0].lqa_requested);

    // The scan is where the operator left it, and the station can call again.
    for (int i = 0; i < 300; ++i)
    {
        b.step();
    }

    CHECK(b.station.scan_phase() == before);
    CHECK(radio.tunes.size() == tunes);
    CHECK(radio.keys.size() == 3U); // one termination, once
    CHECK(b.station.idle() == from_stopped);
    CHECK(b.station.call_blocker().inhibit == inhibit::none);
}

TEST_CASE("An ordinary call stays linked: only a directed LQA call ends itself")
{
    Bench b;
    b.hold_first_channel();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());
    b.link_with(peer);

    for (int i = 0; i < 2000; ++i) // 20 s: long past the LQA termination's window, inside the inactivity timeout
    {
        b.step();
    }

    CHECK(b.station.link_phase() == LinkPhase::linked);
    CHECK_FALSE(b.render_asked());
    CHECK(radio.keys.size() == 2U); // the call and the acknowledgment, nothing since
    CHECK(b.station.unlink_blocker().inhibit == inhibit::none);
}

TEST_CASE("The station that answers a directed LQA call never originates the termination")
{
    Bench b;
    b.scan_to_first_channel();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());
    modem::m141::Ale2GLqaReport request{};
    request.report_requested = true;
    peer.set_lqa_report(request);

    // The peer's directed LQA call; our response with our report; its acknowledgment.
    REQUIRE(peer.begin_call(own_address, b.now_ms()));
    std::ignore = peer.on_transmit_complete(b.now_ms());
    b.station.on_frame(heard(peer.outgoing().words()), true, {}, 1U, b.now);
    REQUIRE(b.station.link_phase() == LinkPhase::responding);
    b.play_leg();
    REQUIRE(peer.on_frame(heard(b.sent_words()), b.now_ms()).action == Ale2GLinkAction::transmit);
    CHECK(peer.has_peer_lqa_report());
    const std::vector<std::uint32_t> acknowledgment{peer.outgoing().words().begin(), peer.outgoing().words().end()};
    REQUIRE(peer.on_transmit_complete(b.now_ms()).action == Ale2GLinkAction::linked);
    b.station.on_frame(heard(acknowledgment), true, {}, 2U, b.now);
    REQUIRE(b.station.link_phase() == LinkPhase::linked);
    const auto linked = transitions(b);
    REQUIRE_FALSE(linked.empty());
    CHECK(linked.back().lqa_requested);

    // While the caller takes its time, the answering station sends nothing more.
    for (int i = 0; i < 2000; ++i) // 20 s, inside the inactivity timeout
    {
        b.step();
    }

    CHECK(b.station.link_phase() == LinkPhase::linked);
    CHECK_FALSE(b.render_asked());
    CHECK(radio.keys.size() == 1U); // our response only

    // The caller's termination ends the link here, and the scan it interrupted resumes.
    REQUIRE(peer.terminate_link());
    b.station.on_frame(heard(peer.outgoing().words()), true, {}, 3U, b.now);
    CHECK(b.station.link_phase() == LinkPhase::idle);
    const auto ended = transitions(b);
    REQUIRE(ended.size() == 1U);
    CHECK(ended[0].cause == 6U); // peer_closed
    b.step();
    CHECK(b.station.scan_phase() == ScanPhase::scanning);
    CHECK(radio.keys.size() == 1U);
}

// The inactivity timeout (Twa) is the core's, 30 s here. These cases guard what
// the station makes of it: its own cause, nothing keyed, the scan as it was.
namespace
{

// Steps of 10 ms until the link is idle; the number of steps taken.
[[nodiscard]] int steps_until_idle(Bench& b, const int limit)
{
    int taken = 0;

    while (taken < limit && b.station.link_phase() != LinkPhase::idle)
    {
        b.step();
        ++taken;
    }

    return taken;
}

} // namespace

TEST_CASE("A link with no ALE traffic ends at the inactivity timeout, and nothing is sent")
{
    Bench b;
    b.hold_first_channel();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());
    b.link_with(peer);
    std::ignore = transitions(b);
    const std::size_t keys = radio.keys.size();

    SECTION("at the timeout and not before")
    {
        for (int i = 0; i < 2900; ++i) // 29 s
        {
            b.step();
        }

        CHECK(b.station.link_phase() == LinkPhase::linked);
        CHECK(steps_until_idle(b, 200) < 200); // inside the next two seconds
    }

    SECTION("the peer's ALE traffic on the link restarts it")
    {
        // The peer's side of the link: its response is out, and it has this station's acknowledgment.
        std::ignore = peer.on_transmit_complete(b.now_ms());
        REQUIRE(peer.on_frame(heard(b.sent_words()), b.now_ms()).action == Ale2GLinkAction::linked);

        for (int i = 0; i < 2000; ++i) // 20 s
        {
            b.step();
        }

        REQUIRE(peer.send_linked_message("QSL"));
        b.station.on_frame(heard(peer.outgoing().words()), true, {}, 9U, b.now);

        for (int i = 0; i < 2900; ++i) // 29 s after the traffic, 49 s after the link
        {
            b.step();
        }

        CHECK(b.station.link_phase() == LinkPhase::linked);
        CHECK(steps_until_idle(b, 200) < 200);
    }

    CHECK(b.station.link_phase() == LinkPhase::idle);
    CHECK_FALSE(b.render_asked());
    CHECK(radio.keys.size() == keys); // no termination, nothing else
    const auto ended = transitions(b);
    REQUIRE(ended.size() == 1U);
    CHECK(ended[0].cause == ale_station::link_cause_inactivity);
    CHECK(ended[0].terminal);
    CHECK(ended[0].status == 0U);
    CHECK(std::string_view{ended[0].diagnostic} == "link ended: no ALE traffic within the inactivity timeout");

    // The channel the operator held is still held, and the station can call again.
    b.step();
    CHECK(b.station.scan_phase() == ScanPhase::manual_hold);
    CHECK(b.station.call_blocker().inhibit == inhibit::none);
    CHECK(radio.keys.size() == keys);
}

TEST_CASE("The link inactivity timeout is the one in the settings record")
{
    Bench b;
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());

    SECTION("5 s")
    {
        Bench::record.summary.link_timeout_s = 5;
        b.hold_first_channel();
        b.link_with(peer);
        std::ignore = transitions(b);

        for (int i = 0; i < 400; ++i) // 4 s
        {
            b.step();
        }

        CHECK(b.station.link_phase() == LinkPhase::linked);
        CHECK(steps_until_idle(b, 200) < 200);
        const auto ended = transitions(b);
        REQUIRE(ended.size() == 1U);
        CHECK(ended[0].cause == ale_station::link_cause_inactivity);
    }

    SECTION("3600 s, the longest")
    {
        Bench::record.summary.link_timeout_s = 3'600;
        b.hold_first_channel();
        b.link_with(peer);
        std::ignore = transitions(b);

        for (int i = 0; i < 3'590; ++i) // 3590 s
        {
            b.step(1'000U);
        }

        CHECK(b.station.link_phase() == LinkPhase::linked);
        CHECK(steps_until_idle(b, 2'000) < 2'000); // inside the next 20 s
        const auto ended = transitions(b);
        REQUIRE(ended.size() == 1U);
        CHECK(ended[0].cause == ale_station::link_cause_inactivity);
    }

    SECTION("0: no timeout, and the link stays until something else ends it")
    {
        Bench::record.summary.link_timeout_s = 0;
        b.hold_first_channel();
        b.link_with(peer);
        std::ignore = transitions(b);
        const std::size_t keys = radio.keys.size();

        for (int i = 0; i < 7'200; ++i) // two hours
        {
            b.step(1'000U);
        }

        CHECK(b.station.link_phase() == LinkPhase::linked);
        CHECK(transitions(b).empty());
        CHECK(radio.keys.size() == keys);
    }

    SECTION("a link that is up keeps the timeout it started with, and the next link has the new one")
    {
        b.hold_first_channel();
        b.link_with(peer); // at the default, 30 s
        std::ignore = transitions(b);
        Bench::record.summary.link_timeout_s = 5; // the endpoint takes settings only on an idle station; the station does not depend on it

        for (int i = 0; i < 2'800; ++i) // 28 s: long past the new value
        {
            b.step();
        }

        CHECK(b.station.link_phase() == LinkPhase::linked);
        CHECK(steps_until_idle(b, 400) < 400); // at 30 s
        REQUIRE(transitions(b).size() == 1U);

        Ale2GLinkStation second;
        REQUIRE(second.configure(peer_address).is_ok());
        b.step();
        b.link_with(second);
        std::ignore = transitions(b);

        for (int i = 0; i < 400; ++i) // 4 s
        {
            b.step();
        }

        CHECK(b.station.link_phase() == LinkPhase::linked);
        CHECK(steps_until_idle(b, 200) < 200);
    }

    CHECK_FALSE(b.render_asked()); // nothing is sent by the timeout
}

TEST_CASE("The answering station leaves a link whose termination it never heard, and its scan resumes")
{
    Bench b;
    b.scan_to_first_channel();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());

    // The peer's call, this station's response, the peer's acknowledgment.
    REQUIRE(peer.begin_call(own_address, b.now_ms()));
    std::ignore = peer.on_transmit_complete(b.now_ms());
    b.station.on_frame(heard(peer.outgoing().words()), true, {}, 1U, b.now);
    REQUIRE(b.station.link_phase() == LinkPhase::responding);
    b.play_leg();
    REQUIRE(peer.on_frame(heard(b.sent_words()), b.now_ms()).action == Ale2GLinkAction::transmit);
    const std::vector<std::uint32_t> acknowledgment{peer.outgoing().words().begin(), peer.outgoing().words().end()};
    REQUIRE(peer.on_transmit_complete(b.now_ms()).action == Ale2GLinkAction::linked);
    b.station.on_frame(heard(acknowledgment), true, {}, 2U, b.now);
    REQUIRE(b.station.link_phase() == LinkPhase::linked);
    std::ignore = transitions(b);
    const std::size_t keys = radio.keys.size();

    // The peer's termination is lost on the way. Without the timeout this
    // station would stay linked, off its scan, with no bound.
    for (int i = 0; i < 2900; ++i) // 29 s
    {
        b.step();
    }

    CHECK(b.station.link_phase() == LinkPhase::linked);
    CHECK(steps_until_idle(b, 200) < 200);
    CHECK(b.station.link_phase() == LinkPhase::idle);
    const auto ended = transitions(b);
    REQUIRE(ended.size() == 1U);
    CHECK(ended[0].cause == ale_station::link_cause_inactivity);
    CHECK(ended[0].origin == 1U); // the peer's exchange
    b.step();
    CHECK(b.station.scan_phase() == ScanPhase::scanning);
    CHECK_FALSE(b.render_asked());
    CHECK(radio.keys.size() == keys);
}

TEST_CASE("A directed LQA call that gets no response, or loses a leg, ends on the existing bounds")
{
    Bench b;
    b.hold_first_channel();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());

    SECTION("no response: the core's reply window, and no termination")
    {
        b.station.call(peer_address, true, b.now);
        b.play_leg();
        b.wait_for_idle_link();
        const Station::SoundOutcome outcome = b.station.take_link_outcome();
        CHECK(outcome.done);
        CHECK_FALSE(outcome.ok);
        CHECK(outcome.why == "no response to the call");

        for (int i = 0; i < 1000; ++i)
        {
            b.step();
        }

        CHECK_FALSE(b.render_asked());
        CHECK(radio.keys.size() == 1U);
        CHECK(b.station.scan_phase() == ScanPhase::manual_hold);
    }

    SECTION("the termination leg fails: the link is dropped here, once")
    {
        lqa_link_with(b, peer);
        std::ignore = transitions(b);
        std::ignore = wait_for_render(b, 10'000U);
        REQUIRE(b.render_asked());
        b.box.status = 0;
        b.box.count = 4800;
        b.box.samples = 0x1000;
        b.box.done = b.box.request;
        b.step(); // rendered, and handed to the radio
        radio.result = {radio.transmit_request, false, 0U};
        b.step(); // the radio could not complete it
        CHECK(b.station.link_phase() == LinkPhase::idle);
        const auto ended = transitions(b);
        REQUIRE(ended.size() == 1U);
        CHECK(ended[0].terminal);
        CHECK(ended[0].cause == 5U); // device_fault

        for (int i = 0; i < 1000; ++i)
        {
            b.step();
        }

        CHECK_FALSE(b.render_asked()); // not tried again
        CHECK(b.station.scan_phase() == ScanPhase::manual_hold);
    }

    SECTION("the transmit path never frees: the wait is bounded and the link stays up")
    {
        lqa_link_with(b, peer);
        radio.audio = false;

        for (int i = 0; i < 800; ++i) // 8 s: past the frame gap and the wait
        {
            b.step();
        }

        CHECK(b.station.link_phase() == LinkPhase::linked);
        CHECK(b.station.detail() == "linked: the LQA link could not be ended; use Unlink");
        radio.audio = true;

        for (int i = 0; i < 800; ++i)
        {
            b.step();
        }

        CHECK_FALSE(b.render_asked()); // given up, not resumed behind the operator's back
        CHECK(radio.keys.size() == 2U);
        REQUIRE(b.station.unlink_blocker().inhibit == inhibit::none); // the operator's Unlink still ends it
        b.station.unlink(b.now);
        b.play_leg();
        CHECK(b.station.link_phase() == LinkPhase::idle);
    }
}

TEST_CASE("No automatic termination is keyed while TX is not permitted")
{
    Bench b;
    b.hold_first_channel();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());
    lqa_link_with(b, peer);

    // The operator switches TX off after the exchange: the endpoint's latch
    // (SetTransmitEnabled(false)), or the record's preference once saved off.
    const bool by_latch = GENERATE(true, false);

    if (by_latch)
    {
        b.tx_disable_latched = true;
    }
    else
    {
        Bench::record.summary.tx_preference = false;
    }

    CHECK(b.snapshot_tx_inhibit() == inhibit::permission_off);

    for (int i = 0; i < 1000; ++i)
    {
        b.step();
    }

    CHECK(b.station.link_phase() == LinkPhase::linked);
    CHECK_FALSE(b.render_asked());
    CHECK(radio.keys.size() == 2U);
    CHECK(b.station.detail() == "linked: TX is off, so the LQA link was not ended; use Unlink");

    // Permission coming back does not key it later, unasked.
    b.tx_disable_latched = false;
    Bench::record.summary.tx_preference = true;
    CHECK(b.snapshot_tx_inhibit() == inhibit::none);

    for (int i = 0; i < 1000; ++i)
    {
        b.step();
    }

    CHECK_FALSE(b.render_asked());
    CHECK(radio.keys.size() == 2U);
}

// The finding this guards: the endpoint used to tell the station "TX is not
// permitted" whenever the Snapshot's TX inhibit was not none, and that
// includes output_not_ready, the transmit path being busy for a moment. The
// station read it as TX switched off and dropped the termination for good.
TEST_CASE("A transmit path that is not ready for a moment delays the LQA termination; it does not cancel it")
{
    Bench b;
    b.hold_first_channel();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());
    lqa_link_with(b, peer);

    const bool renderer = GENERATE(false, true); // which half of the path is away
    const std::uint32_t renderer_magic = b.box.magic;

    if (renderer)
    {
        b.box.magic = 0; // the modem core's renderer is not up
    }
    else
    {
        radio.audio = false; // the radio's audio OUT is not running
    }

    REQUIRE_FALSE(b.station.transmit_ready());
    CHECK(b.snapshot_tx_inhibit() == inhibit::output_not_ready); // what the Snapshot shows meanwhile

    for (int i = 0; i < 300; ++i) // 3 s: past the frame gap, inside the wait
    {
        b.step();
    }

    CHECK(b.station.link_phase() == LinkPhase::linked);
    CHECK_FALSE(b.render_asked());
    CHECK(b.station.detail() == "linked"); // not "TX is off": nobody switched it off

    b.box.magic = renderer_magic;
    radio.audio = true;
    REQUIRE(b.station.transmit_ready());
    CHECK(wait_for_render(b, 100U) <= 20U); // the termination, as soon as the path is back
    REQUIRE(b.render_asked());
    CHECK(b.station.detail() == "LQA exchange complete; ending the link");
    b.play_leg();
    CHECK(b.station.link_phase() == LinkPhase::idle);
    CHECK(radio.keys.size() == 3U);
    CHECK(b.station.detail() == "link ended after the LQA exchange");
    std::ignore = peer.on_frame(heard(b.sent_words()), b.now_ms());
    CHECK(peer.state() == modem::m141::Ale2GLinkState::idle); // the peer heard an ordinary termination
}

TEST_CASE("The LQA termination is not keyed on a turn later than its bound, even when that turn finds the path ready")
{
    Bench b;
    b.hold_first_channel();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());
    lqa_link_with(b, peer);
    radio.audio = false;

    for (int i = 0; i < 690; ++i) // 6.9 s: inside the frame gap (1.96 s) plus the wait (5 s)
    {
        b.step();
    }

    REQUIRE(b.station.link_phase() == LinkPhase::linked);
    REQUIRE(b.station.detail() == "linked"); // still waiting

    // The path comes back, and the next service turn is the first one past
    // the bound: nothing ran in between to give up on a not-ready path.
    radio.audio = true;
    b.step(200U);
    CHECK_FALSE(b.render_asked());
    CHECK(b.station.link_phase() == LinkPhase::linked);
    CHECK(b.station.detail() == "linked: the LQA link could not be ended; use Unlink");

    for (int i = 0; i < 800; ++i)
    {
        b.step();
    }

    CHECK_FALSE(b.render_asked());
    CHECK(radio.keys.size() == 2U);
    CHECK(b.station.unlink_blocker().inhibit == inhibit::none); // the operator's Unlink still ends it
}

TEST_CASE("A directed LQA call the peer answers without a report ends itself and says the report is missing")
{
    Bench b;
    b.hold_first_channel();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());

    // The peer hears the call as a plain one (a station that does not do
    // LQA): its response carries no report. A twin of this station makes
    // that plain call for the peer to answer.
    Ale2GLinkStation twin;
    REQUIRE(twin.configure(own_address).is_ok());
    REQUIRE(b.station.call_blocker().inhibit == inhibit::none);
    b.station.call(peer_address, true, b.now);
    b.play_leg();
    REQUIRE(twin.begin_call(peer_address, b.now_ms()));
    REQUIRE(peer.on_frame(heard(twin.outgoing().words()), b.now_ms()).action == Ale2GLinkAction::transmit);
    b.station.on_frame(heard(peer.outgoing().words()), true, {}, 9U, b.now);
    CHECK_FALSE(b.station.take_peer_report().present); // nothing to deliver, and nothing made up
    CHECK_FALSE(b.station.peer_lqa().has_value());
    REQUIRE(peer.on_transmit_complete(b.now_ms()).action == Ale2GLinkAction::none);
    b.play_leg();
    REQUIRE(b.station.link_phase() == LinkPhase::linked);
    CHECK(b.station.detail() == "linked; the peer sent no LQA report");
    REQUIRE(peer.on_frame(heard(b.sent_words()), b.now_ms()).action == Ale2GLinkAction::linked);

    std::ignore = wait_for_render(b, 10'000U);
    REQUIRE(b.render_asked());
    CHECK(b.station.detail() == "no LQA report from the peer; ending the link");
    b.play_leg();
    CHECK(b.station.link_phase() == LinkPhase::idle);
    CHECK(b.station.detail() == "link ended; the peer sent no LQA report");
    CHECK_FALSE(b.station.take_peer_report().present);
    CHECK(b.station.scan_phase() == ScanPhase::manual_hold);
    std::ignore = peer.on_frame(heard(b.sent_words()), b.now_ms());
    CHECK(peer.state() == modem::m141::Ale2GLinkState::idle); // the peer heard an ordinary termination
}

TEST_CASE("Whatever ends a directed LQA link first, one termination at most goes out")
{
    Bench b;
    b.hold_first_channel();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());
    lqa_link_with(b, peer);
    std::ignore = b.station.take_link_outcome();

    SECTION("the operator's Unlink inside the frame gap")
    {
        REQUIRE(b.station.unlink_blocker().inhibit == inhibit::none);
        b.station.unlink(b.now);
        b.play_leg();
        const Station::SoundOutcome outcome = b.station.take_link_outcome();
        CHECK(outcome.done);
        CHECK(outcome.ok);
        CHECK(b.station.detail() == "link ended");
    }

    SECTION("the peer's own termination inside the frame gap")
    {
        REQUIRE(peer.terminate_link());
        b.station.on_frame(heard(peer.outgoing().words()), true, {}, 9U, b.now);
        CHECK(b.station.link_phase() == LinkPhase::idle);
    }

    SECTION("Scan stop inside the frame gap")
    {
        b.station.scan(scan_stop, b.now);
        b.step();
        CHECK(b.station.link_phase() == LinkPhase::idle);
    }

    const std::size_t keys = radio.keys.size();

    for (int i = 0; i < 1000; ++i)
    {
        b.step();
    }

    CHECK(b.station.link_phase() == LinkPhase::idle);
    CHECK_FALSE(b.render_asked());
    CHECK(radio.keys.size() == keys);
}

TEST_CASE("A directed LQA call whose inactivity timeout passes inside the frame gap ends once, and no termination goes out")
{
    const bool from_stopped = GENERATE(false, true);
    Bench b;
    Bench::record.summary.link_timeout_s = 1; // shorter than the frame gap before the termination
    REQUIRE(frame_gap_ms > 1'000U);

    if (from_stopped)
    {
        b.stop_on_first_channel();
    }
    else
    {
        b.hold_first_channel();
    }

    const ScanPhase before = b.station.scan_phase();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());
    lqa_link_with(b, peer);
    std::ignore = b.station.take_link_outcome();
    std::ignore = transitions(b);
    const std::size_t keys = radio.keys.size();
    const std::uint32_t linked_ms = b.now_ms();

    // Linked for the timeout, with the termination still waiting for its gap.
    for (int i = 0; i < 90; ++i) // 0.9 s
    {
        b.step();
    }

    CHECK(b.station.link_phase() == LinkPhase::linked);
    CHECK_FALSE(b.render_asked());
    CHECK(steps_until_idle(b, 20) < 20); // inside the next 0.2 s
    CHECK(b.now_ms() - linked_ms < frame_gap_ms);
    CHECK(b.station.detail() == "link ended: no ALE traffic within the inactivity timeout");

    // One terminal event, the inactivity timeout, of an exchange that asked for LQA.
    const auto ended = transitions(b);
    REQUIRE(ended.size() == 1U);
    CHECK(ended[0].old_phase == LinkPhase::linked);
    CHECK(ended[0].new_phase == LinkPhase::idle);
    CHECK(ended[0].terminal);
    CHECK(ended[0].cause == ale_station::link_cause_inactivity);
    CHECK(ended[0].status == 0U);
    CHECK(ended[0].lqa_requested);

    // The termination's own time comes and goes: nothing is rendered or keyed
    // for a link that is over, and no second ending is reported.
    for (int i = 0; i < 1000; ++i) // 10 s, past the gap and past the termination's bound
    {
        b.step();
    }

    CHECK(b.station.link_phase() == LinkPhase::idle);
    CHECK_FALSE(b.render_asked());
    CHECK(radio.keys.size() == keys);
    CHECK(transitions(b).empty());
    CHECK_FALSE(b.station.take_link_outcome().done);

    // The scan is where the operator left it, and the station can call again.
    CHECK(b.station.scan_phase() == before);
    CHECK(b.station.idle() == from_stopped);
    CHECK(b.station.call_blocker().inhibit == inhibit::none);
}

// The core answers a request for the version or the capabilities inside the
// handshake (A.5.6.6): in the response to a call, and in the acknowledgment of
// a response. The answers are the core's; the station sets neither, so they are
// the core's defaults. These cases guard what a longer leg makes of the station:
// one frame the modem core takes, keyed once, the link still completing, and a
// capabilities report that states the inactivity timeout of the settings record.
namespace
{

// The AMD text in a word list: the characters of the first CMD word that is
// neither an LQA word nor a capabilities report, and of the DATA and REP words
// after it.
[[nodiscard]] std::string amd_text(const std::vector<std::uint32_t>& words)
{
    using namespace modem::m141;
    std::string text;

    for (std::size_t index = 0; index < words.size(); ++index)
    {
        if (ale_word_type(words[index]) != Ale2GWordType::cmd || ale_is_lqa_word(words[index]) || ale_is_capabilities_report_word(words[index]))
        {
            continue;
        }

        for (std::size_t next = index; next < words.size(); ++next)
        {
            const Ale2GWordType type = ale_word_type(words[next]);

            if (next != index && type != Ale2GWordType::data && type != Ale2GWordType::rep)
            {
                break;
            }

            for (std::size_t character = 0; character < 3U; ++character)
            {
                text += ale_word_character(words[next], character);
            }
        }

        break;
    }

    return text;
}

// A frame from the peer to this station whose message section asks for the
// capabilities and the version, and for an LQA report when with_lqa is set.
[[nodiscard]] std::vector<std::uint32_t> asking_frame(const bool with_lqa)
{
    using namespace modem::m141;
    Ale2GFrame frame{};
    REQUIRE(frame.add_address(Ale2GWordType::to, own_address).is_ok());

    if (with_lqa)
    {
        Ale2GLqaReport request{};
        request.report_requested = true;
        REQUIRE(frame.add_word(ale_build_lqa_word(request)).is_ok());
    }

    REQUIRE(frame.add_word(ale_build_capabilities_query_word()).is_ok());
    REQUIRE(frame.add_word(ale_build_version_query_word(Ale2GVersionQuery{})).is_ok());
    REQUIRE(frame.add_address(Ale2GWordType::tis, peer_address).is_ok());
    return {frame.words().begin(), frame.words().end()};
}

} // namespace

TEST_CASE("A call that asks for the capabilities and the version is answered in the response, in one frame")
{
    using namespace modem::m141;
    const std::uint32_t timeout_s = GENERATE(30U, 0U, 600U);
    Bench b;
    Bench::record.summary.link_timeout_s = timeout_s;
    b.scan_to_first_channel();

    // The peer's side of an ordinary call, so it can take the response.
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());
    REQUIRE(peer.begin_call(own_address, b.now_ms()));
    std::ignore = peer.on_transmit_complete(b.now_ms());

    // What reaches this station is that call with the three requests in it.
    b.station.on_frame(heard(asking_frame(true)), true, {}, 1U, b.now);
    REQUIRE(b.station.link_phase() == LinkPhase::responding);
    b.play_leg(); // the frame was handed to the modem core: one of more than txrFRAME_WORDS_MAX words is not
    const std::vector<std::uint32_t> response = b.sent_words();
    CHECK(response.size() <= txrFRAME_WORDS_MAX);
    CHECK(response.size() >= 2U + 1U + ale_capabilities_report_words + 6U); // two addresses at least, the LQA word, the report, 17 characters
    CHECK(radio.keys.size() == 1U);

    // The caller reads all three answers from it.
    REQUIRE(peer.on_frame(heard(response), b.now_ms()).action == Ale2GLinkAction::transmit);
    CHECK(peer.has_peer_lqa_report());
    REQUIRE(peer.has_peer_capabilities());
    CHECK(peer.peer_capabilities().activity_timeout == ale_capabilities_twa_code(timeout_s));
    CHECK(peer.peer_capabilities().protocols == ale_vap_accepting_amd);
    CHECK(peer.peer_capabilities().polling == ale_pp_lqa_report);
    CHECK(amd_text(response).starts_with("MODEM-CORE ALE 2G"));

    // The link completes on the caller's acknowledgment, and nothing more is sent.
    const std::vector<std::uint32_t> acknowledgment{peer.outgoing().words().begin(), peer.outgoing().words().end()};
    REQUIRE(peer.on_transmit_complete(b.now_ms()).action == Ale2GLinkAction::linked);
    b.station.on_frame(heard(acknowledgment), true, {}, 2U, b.now);
    REQUIRE(b.station.link_phase() == LinkPhase::linked);

    for (int i = 0; i < 300; ++i) // 3 s
    {
        b.step();
    }

    CHECK(b.station.link_phase() == LinkPhase::linked);
    CHECK_FALSE(b.render_asked());
    CHECK(radio.keys.size() == 1U);
}

TEST_CASE("A response that asks for the capabilities and the version is answered in the acknowledgment, in one frame")
{
    using namespace modem::m141;
    Bench b;
    b.hold_first_channel();
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());

    REQUIRE(b.station.call_blocker().inhibit == inhibit::none);
    b.station.call(peer_address, false, b.now);
    b.play_leg();
    REQUIRE(peer.on_frame(heard(b.sent_words()), b.now_ms()).action == Ale2GLinkAction::transmit);
    const std::size_t plain_words = peer.outgoing().words().size();
    std::ignore = peer.on_transmit_complete(b.now_ms());

    // What reaches this station is the peer's response with the two requests in it.
    b.station.on_frame(heard(asking_frame(false)), true, {}, 1U, b.now);
    REQUIRE(b.station.link_phase() == LinkPhase::calling); // the acknowledgment
    b.play_leg();
    REQUIRE(b.station.link_phase() == LinkPhase::linked);
    const std::vector<std::uint32_t> acknowledgment = b.sent_words();
    CHECK(acknowledgment.size() <= txrFRAME_WORDS_MAX);
    CHECK(acknowledgment.size() >= plain_words + ale_capabilities_report_words + 6U);
    CHECK(radio.keys.size() == 2U); // the call and the acknowledgment
    const Station::SoundOutcome outcome = b.station.take_link_outcome();
    CHECK(outcome.done);
    CHECK(outcome.ok);

    // The peer links on it and reads both answers.
    REQUIRE(peer.on_frame(heard(acknowledgment), b.now_ms()).action == Ale2GLinkAction::linked);
    REQUIRE(peer.has_peer_capabilities());
    CHECK(peer.peer_capabilities().activity_timeout == ale_capabilities_twa_code(ale_station::settings::default_link_timeout_s));
    CHECK(amd_text(acknowledgment).starts_with("MODEM-CORE ALE 2G"));

    // An ordinary link from here: nothing more is sent.
    for (int i = 0; i < 300; ++i) // 3 s
    {
        b.step();
    }

    CHECK(b.station.link_phase() == LinkPhase::linked);
    CHECK_FALSE(b.render_asked());
    CHECK(radio.keys.size() == 2U);
}

// The same two exchanges in the time the frames take on the air. A word lasts
// 392 ms (Trw), so the response with the three answers plays for more than 7 s,
// and so does the acknowledgment with two. The modem core's default reply
// window (ale_default_reply_window_ms, 5036 ms) is shorter. The core counts it
// to the END of a reply unless the waiting station's receiver reports the
// reply's words as they arrive (Ale2GLinkStation::note_reply_word, A.5.5.3.3):
// then a reply that started inside the window is waited for to its end.
//
// Two peers wait in each case, both on the core's default timing and both
// ticked every 10 ms through the whole frame. One is given each word of this
// station's frame once it has been on the air, as a receiver gives them: it
// waits for the end of the frame, reads the answers and links. The other is
// given no words, as a host whose receiver reports none: it gives up at the
// window, with the frame still on the air. No timeout is enlarged, in the test
// or in the station. The cases above deliver every frame at once and show none
// of this.
namespace
{

// One leg in the time it takes on the air: the render, the frame's words at
// 392 ms each, the unkey. each_step runs after every 10 ms step, with the time
// the frame has been on the air.
template <typename EachStep> void play_leg_on_air_time(Bench& b, EachStep each_step)
{
    using namespace modem::m141;
    REQUIRE(b.render_asked());
    const std::uint32_t frame_ms = b.frame.count * ale_redundant_word_ms;
    b.box.status = 0;
    b.box.count = frame_ms * 48U; // 48 kHz
    b.box.samples = 0x1000;       // never read: the fake radio plays nothing
    b.box.done = b.box.request;
    b.step(); // rendered, and handed to the radio
    each_step(0U);
    REQUIRE(b.station.sounding());

    for (std::uint32_t on_air_ms = 10U; on_air_ms <= frame_ms; on_air_ms += 10U)
    {
        b.step();
        each_step(on_air_ms);
        REQUIRE(b.station.sounding());
    }

    radio.result = {radio.transmit_request, true, 0U};
    b.step(); // played and unkeyed
    each_step(frame_ms + 10U);
    REQUIRE_FALSE(b.station.sounding());
}

// A peer that waits for this station's frame, and what it did while it waited.
struct Waiting
{
    modem::m141::Ale2GLinkStation link{};
    bool receiver_reports_words = false;
    std::size_t words_reported = 0;
    modem::m141::Ale2GLinkAbort reason{modem::m141::Ale2GLinkAbort::none};
    std::uint32_t gave_up_ms = 0; // after the end of its own frame

    // One turn of the peer, the frame having been on the air for on_air_ms: its
    // receiver hands over each word that is complete, then its timer runs.
    void turn(const std::vector<std::uint32_t>& words, const std::uint32_t on_air_ms, const std::uint32_t now_ms, const std::uint32_t since_ms) noexcept
    {
        using namespace modem::m141;

        while (receiver_reports_words && words_reported < words.size() && on_air_ms >= (static_cast<std::uint32_t>(words_reported) + 1U) * ale_redundant_word_ms)
        {
            std::ignore = link.note_reply_word(words[words_reported], now_ms);
            ++words_reported;
        }

        const Ale2GLinkEvent event = link.on_tick(now_ms);

        if (event.action == Ale2GLinkAction::aborted && gave_up_ms == 0U)
        {
            reason = event.abort_reason;
            gave_up_ms = now_ms - since_ms;
        }
    }
};

} // namespace

TEST_CASE("A call that asks for the capabilities and the version links in the time the frames take on the air")
{
    using namespace modem::m141;
    Bench b;
    b.scan_to_first_channel();

    // Two callers have sent the same call and wait for the response.
    Waiting peer{};
    peer.receiver_reports_words = true;
    Waiting silent{};

    for (Waiting* const caller : {&peer, &silent})
    {
        REQUIRE(caller->link.configure(peer_address).is_ok()); // the core's default timing
        REQUIRE(caller->link.begin_call(own_address, b.now_ms()));
        std::ignore = caller->link.on_transmit_complete(b.now_ms());
    }

    const std::uint32_t call_end_ms = b.now_ms();

    b.station.on_frame(heard(asking_frame(true)), true, {}, 1U, b.now);
    REQUIRE(b.station.link_phase() == LinkPhase::responding);
    play_leg_on_air_time(b,
                         [&](const std::uint32_t on_air_ms)
                         {
                             const std::vector<std::uint32_t> on_air = b.sent_words();
                             peer.turn(on_air, on_air_ms, b.now_ms(), call_end_ms);
                             silent.turn(on_air, on_air_ms, b.now_ms(), call_end_ms);
                         });
    const std::vector<std::uint32_t> response = b.sent_words();
    const std::uint32_t response_ms = static_cast<std::uint32_t>(response.size()) * ale_redundant_word_ms;
    REQUIRE(response_ms > ale_default_reply_window_ms); // or the case shows nothing
    CHECK(b.now_ms() - call_end_ms >= response_ms);
    CHECK(radio.keys.size() == 1U);
    REQUIRE(b.station.link_phase() == LinkPhase::waiting_ack);

    // The caller whose receiver reported the words is still waiting when the
    // frame ends. It reads the answers and acknowledges.
    CHECK(peer.words_reported == response.size());
    CHECK(peer.reason == Ale2GLinkAbort::none);
    REQUIRE(peer.link.state() == Ale2GLinkState::awaiting_response);
    REQUIRE(peer.link.on_frame(heard(response), b.now_ms()).action == Ale2GLinkAction::transmit);
    CHECK(peer.link.has_peer_lqa_report());
    CHECK(peer.link.has_peer_capabilities());
    const std::vector<std::uint32_t> acknowledgment{peer.link.outgoing().words().begin(), peer.link.outgoing().words().end()};

    // The acknowledgment on the air. The station's own window for it began at
    // its unkey, and the acknowledgment is a short frame.
    for (std::uint32_t elapsed = 0; elapsed < acknowledgment.size() * ale_redundant_word_ms; elapsed += 10U)
    {
        b.step();
        REQUIRE(b.station.link_phase() == LinkPhase::waiting_ack);
    }

    REQUIRE(peer.link.on_transmit_complete(b.now_ms()).action == Ale2GLinkAction::linked);
    b.station.on_frame(heard(acknowledgment), true, {}, 2U, b.now);
    REQUIRE(b.station.link_phase() == LinkPhase::linked);
    CHECK(radio.keys.size() == 1U);

    // The caller that was given no words gave up at the window, before the
    // response's last word.
    CHECK(silent.reason == Ale2GLinkAbort::response_timeout);
    CHECK(silent.gave_up_ms >= ale_default_reply_window_ms);
    CHECK(silent.gave_up_ms < response_ms);
}

TEST_CASE("A response that asks for the capabilities and the version links in the time the frames take on the air")
{
    using namespace modem::m141;
    Bench b;
    b.hold_first_channel();
    Waiting peer{};
    peer.receiver_reports_words = true;
    Waiting silent{};
    REQUIRE(peer.link.configure(peer_address).is_ok()); // the core's default timing
    REQUIRE(silent.link.configure(peer_address).is_ok());

    REQUIRE(b.station.call_blocker().inhibit == inhibit::none);
    b.station.call(peer_address, false, b.now);
    play_leg_on_air_time(b, [](std::uint32_t) {});
    REQUIRE(peer.link.on_frame(heard(b.sent_words()), b.now_ms()).action == Ale2GLinkAction::transmit);
    REQUIRE(silent.link.on_frame(heard(b.sent_words()), b.now_ms()).action == Ale2GLinkAction::transmit);

    // The response with the two requests in it, on the air: the station waits
    // for it on its own response window, which a response of this length fits.
    const std::vector<std::uint32_t> response = asking_frame(false);

    for (std::uint32_t elapsed = 0; elapsed < response.size() * ale_redundant_word_ms; elapsed += 10U)
    {
        b.step();
        REQUIRE(b.station.link_phase() == LinkPhase::waiting_response);
    }

    std::ignore = peer.link.on_transmit_complete(b.now_ms());
    std::ignore = silent.link.on_transmit_complete(b.now_ms());
    const std::uint32_t response_end_ms = b.now_ms();

    b.station.on_frame(heard(response), true, {}, 1U, b.now);
    REQUIRE(b.station.link_phase() == LinkPhase::calling); // the acknowledgment
    play_leg_on_air_time(b,
                         [&](const std::uint32_t on_air_ms)
                         {
                             const std::vector<std::uint32_t> on_air = b.sent_words();
                             peer.turn(on_air, on_air_ms, b.now_ms(), response_end_ms);
                             silent.turn(on_air, on_air_ms, b.now_ms(), response_end_ms);
                         });
    REQUIRE(b.station.link_phase() == LinkPhase::linked);
    const std::vector<std::uint32_t> acknowledgment = b.sent_words();
    const std::uint32_t acknowledgment_ms = static_cast<std::uint32_t>(acknowledgment.size()) * ale_redundant_word_ms;
    REQUIRE(acknowledgment_ms > ale_default_reply_window_ms); // or the case shows nothing
    CHECK(b.now_ms() - response_end_ms >= acknowledgment_ms);
    CHECK(radio.keys.size() == 2U); // the call and the acknowledgment
    const Station::SoundOutcome outcome = b.station.take_link_outcome();
    CHECK(outcome.done);
    CHECK(outcome.ok);

    // The peer whose receiver reported the words is still waiting when the
    // frame ends. It links on it and has the report.
    CHECK(peer.words_reported == acknowledgment.size());
    CHECK(peer.reason == Ale2GLinkAbort::none);
    REQUIRE(peer.link.state() == Ale2GLinkState::awaiting_ack);
    REQUIRE(peer.link.on_frame(heard(acknowledgment), b.now_ms()).action == Ale2GLinkAction::linked);
    CHECK(peer.link.has_peer_capabilities());

    // The peer that was given no words gave up at the window, before the
    // acknowledgment's last word. This station is linked from its unkey and
    // has no word of that; such a link ends here on the inactivity timeout,
    // with nothing more keyed.
    CHECK(silent.reason == Ale2GLinkAbort::acknowledgment_timeout);
    CHECK(silent.gave_up_ms >= ale_default_reply_window_ms);
    CHECK(silent.gave_up_ms < acknowledgment_ms);

    for (std::uint32_t elapsed = 0; elapsed < (ale_station::settings::default_link_timeout_s * 1000U) + 1000U && b.station.link_phase() != LinkPhase::idle; elapsed += 100U)
    {
        b.step(100U);
    }

    CHECK(b.station.link_phase() == LinkPhase::idle);
    CHECK_FALSE(b.render_asked());
    CHECK(radio.keys.size() == 2U);
}

TEST_CASE("A transmission deadline requests abort but keeps the station busy until checked unkey")
{
    Bench b;
    b.hold_first_channel();
    b.station.sound(false, b.now);
    REQUIRE(b.render_asked());
    b.box.status = 0;
    b.box.count = 4800;
    b.box.samples = 0x1000;
    b.box.done = b.box.request;
    b.step();
    REQUIRE(b.station.sounding());
    radio.complete_abort = false; // lost unkey reply: no completion yet
    const auto render_request = b.box.request;
    b.step(10'101U); // 100 ms of samples, then the station's 10 s margin
    CHECK(radio.aborts == 1U);
    CHECK(b.station.sounding());
    CHECK_FALSE(b.station.take_sound_outcome().done);
    CHECK(b.station.sound_blocker().inhibit != inhibit::none);
    CHECK(b.station.call_blocker().inhibit != inhibit::none);
    CHECK(b.station.detail() == "the radio service did not finish the transmission; waiting for receive recovery");
    b.step(10'000U);
    CHECK(radio.aborts == 1U); // no command flood while waiting
    CHECK(b.station.sounding());
    CHECK(b.box.request == render_request); // no new render may reuse the samples
    radio.result = {radio.transmit_request, false, 0U};
    b.step();
    CHECK_FALSE(b.station.sounding());
    const auto outcome = b.station.take_sound_outcome();
    CHECK(outcome.done);
    CHECK_FALSE(outcome.ok);
    CHECK(outcome.why == "the radio service did not finish the transmission");
}

TEST_CASE("A sounding requires channel and group transmit permission")
{
    Bench b;
    b.hold_first_channel();
    REQUIRE(b.station.sound_blocker().inhibit == inhibit::none);

    const bool channel_allowed = GENERATE(false, true);
    const bool group_allowed = GENERATE(false, true);
    const bool sounding_allowed = GENERATE(false, true);
    Bench::record.summary.group_sounding = sounding_allowed;
    Bench::record.summary.channel_tx = channel_allowed ? 0b11U : 0b10U;
    Bench::record.summary.group_tx = group_allowed;
    const auto blocker = b.station.sound_blocker();
    CHECK((blocker.inhibit == inhibit::none) == (channel_allowed && group_allowed && sounding_allowed));
    CHECK_FALSE(b.render_asked());
    CHECK(radio.keys.empty());
}

TEST_CASE("Receive-only controller loss restores only scans held for an automatic answer")
{
    Bench b;
    Bench::record.summary.loss_policy = 2U;
    const ScanPhase original = GENERATE(ScanPhase::scanning, ScanPhase::manual_hold, ScanPhase::stopped);
    const unsigned phase = GENERATE(0U, 1U, 2U); // rendering, keyed, waiting for acknowledgment
    if (original == ScanPhase::scanning)
    {
        b.scan_to_first_channel();
    }
    else if (original == ScanPhase::manual_hold)
    {
        b.hold_first_channel();
    }
    else
    {
        b.stop_on_first_channel();
    }
    Ale2GLinkStation peer;
    REQUIRE(peer.configure(peer_address).is_ok());
    REQUIRE(peer.begin_call(own_address, b.now_ms()));
    b.station.on_frame(heard(peer.outgoing().words()), true, {}, 1U, b.now);
    REQUIRE(b.station.link_phase() == LinkPhase::responding);
    if (phase == 2U)
    {
        b.play_leg();
        REQUIRE(b.station.link_phase() == LinkPhase::waiting_ack);
    }
    else if (phase == 1U)
    {
        b.box.status = 0;
        b.box.count = 4800;
        b.box.samples = 0x1000;
        b.box.done = b.box.request;
        b.step();
        REQUIRE(radio.keys.size() == 1U);
    }
    const auto keys = radio.keys.size();
    std::ignore = b.station.controller_lost(b.now);
    std::ignore = b.station.controller_lost(b.now); // repeated notification before cleanup
    b.step();                                       // a cancelled render or transmit releases its station leg
    b.step();                                       // the scan can resume only after that leg has released the radio
    CHECK(b.station.hold() == Hold::controller_receive_only);
    CHECK(b.snapshot_tx_inhibit() == inhibit::controller_loss);
    CHECK(b.station.link_phase() == LinkPhase::idle);
    CHECK(b.station.scan_phase() == original);
    CHECK(b.station.receive_phase() == ReceivePhase::receiving);
    b.step(250U);
    b.step();
    b.step();
    CHECK(b.station.confirmed_hz() == (original == ScanPhase::scanning ? channel_b_hz : channel_a_hz));
    CHECK(radio.keys.size() == keys);
}

// A sounding repeats TIS [N5P] DATA [WU ] for the sender's whole scan period.
// The first copy is published as a reception while the next is on the air;
// the scan must stay on the channel until the words stop for a frame gap, or
// the retune cuts the next copy after its first word (seen on the air
// 2026-12-07 to 12-10: N5PWU, then "N5P" credited to the next channel).
TEST_CASE("A reception does not end the signal hold: the scan stays until a frame gap with no word")
{
    Bench bench;
    bench.scan_to_first_channel();
    const std::size_t tunes = radio.tunes.size();
    constexpr std::uint32_t word_ms = 392U;

    // Twenty seconds of sounding, a reception published after every two words.
    for (unsigned word = 1U; word <= 51U; ++word)
    {
        region.words_accepted = region.words_accepted + 1U;
        if ((word % 2U) == 0U)
        {
            region.receptions_heard = region.receptions_heard + 1U;
        }
        for (std::uint32_t ms = 0U; ms < word_ms; ms += 8U)
        {
            bench.step(8U);
            REQUIRE(bench.station.scan_phase() == ScanPhase::signal_hold);
        }
    }
    CHECK(radio.tunes.size() == tunes);
    CHECK(bench.station.confirmed_hz() == channel_a_hz);

    // The words stop (the last one a word time ago): one frame gap after it the
    // dwell resumes where it paused and then runs out, and the scan moves on.
    for (std::uint32_t ms = 0U; ms < (4U * word_ms) - 20U; ms += 10U)
    {
        bench.step();
        REQUIRE(bench.station.scan_phase() == ScanPhase::signal_hold);
    }
    for (int i = 0; i < 60 && radio.tunes.size() == tunes; ++i)
    {
        bench.step();
    }
    REQUIRE(radio.tunes.size() == tunes + 1U);
    CHECK(radio.tunes.back() == channel_b_hz);
}

// A hold pressed while a slow radio tunes waits for that channel (2026-12-13:
// on the FT-817 a third of the presses fell in a tune and were refused).
TEST_CASE("A hold during a tune waits for the channel and holds it once confirmed")
{
    Bench b;
    radio.slow = true;
    b.station.scan(scan_start, b.now);
    b.step();
    REQUIRE(b.station.scan_phase() == ScanPhase::tuning);

    REQUIRE(b.station.scan_blocker(scan_hold).inhibit == inhibit::none);
    b.station.scan(scan_hold, b.now);
    CHECK(b.station.hold_queued());
    CHECK(b.station.scan_phase() == ScanPhase::tuning);
    CHECK(b.station.scan_blocker(scan_hold).inhibit == inhibit::busy); // one at a time
    b.step();
    CHECK_FALSE(b.station.take_hold_outcome().done); // still tuning

    radio.finish_tune();
    b.step();
    CHECK(b.station.scan_phase() == ScanPhase::manual_hold);
    CHECK(b.station.confirmed_hz() == channel_a_hz);
    const auto outcome = b.station.take_hold_outcome();
    CHECK(outcome.done);
    CHECK(outcome.ok);
    CHECK_FALSE(b.station.take_hold_outcome().done); // once

    // Held: no further step, whatever the dwell.
    b.step(1000U);
    CHECK(b.station.scan_phase() == ScanPhase::manual_hold);
    CHECK(radio.tunes.size() == 1U);
}

TEST_CASE("A queued hold fails when its channel is not confirmed, the scan stops, or the scan resumes")
{
    Bench b;
    radio.slow = true;
    b.station.scan(scan_start, b.now);
    b.step();
    REQUIRE(b.station.scan_phase() == ScanPhase::tuning);

    SECTION("the tune fails and the scan faults")
    {
        b.station.scan(scan_hold, b.now);
        for (int attempt = 0; attempt < 8 && b.station.scan_phase() == ScanPhase::tuning; ++attempt)
        {
            radio.finish_tune(false);
            b.step();
            b.step();
        }
        CHECK(b.station.scan_phase() == ScanPhase::faulted);
        const auto outcome = b.station.take_hold_outcome();
        CHECK(outcome.done);
        CHECK_FALSE(outcome.ok);
        CHECK_FALSE(outcome.why.empty());
        CHECK_FALSE(b.station.hold_queued());
    }

    SECTION("scan stop")
    {
        b.station.scan(scan_hold, b.now);
        REQUIRE(b.station.scan_blocker(scan_stop).inhibit == inhibit::none);
        b.station.scan(scan_stop, b.now);
        const auto outcome = b.station.take_hold_outcome();
        CHECK(outcome.done);
        CHECK_FALSE(outcome.ok);
        CHECK(b.station.scan_phase() == ScanPhase::stopped);
    }

    SECTION("resume cancels it, and the tune goes on into the scan")
    {
        b.station.scan(scan_hold, b.now);
        REQUIRE(b.station.scan_blocker(scan_resume).inhibit == inhibit::none);
        b.station.scan(scan_resume, b.now);
        const auto outcome = b.station.take_hold_outcome();
        CHECK(outcome.done);
        CHECK_FALSE(outcome.ok);
        CHECK(b.station.scan_phase() == ScanPhase::tuning);
        radio.finish_tune();
        b.step();
        CHECK(b.station.scan_phase() == ScanPhase::scanning);
        CHECK(b.station.confirmed_hz() == channel_a_hz);
    }
}

TEST_CASE("Without a queued hold, resume during a tune is still refused")
{
    Bench b;
    radio.slow = true;
    b.station.scan(scan_start, b.now);
    b.step();
    REQUIRE(b.station.scan_phase() == ScanPhase::tuning);
    CHECK(b.station.scan_blocker(scan_resume).inhibit == inhibit::busy);
    CHECK_FALSE(b.station.take_hold_outcome().done);
}
