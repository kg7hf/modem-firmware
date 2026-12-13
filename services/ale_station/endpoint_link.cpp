/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The endpoint's calls (ALE1 v1.0 sections 6, 8 and 9): Call (ordinary or
// with a directed LQA request) and Unlink, the link_transition and peer_lqa
// events, and each reception's frame handed to the station's link
// (station_link.cpp). Automatic answer is the active record's auto_answer,
// and only ever with TX permitted.

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

#include "endpoint.hpp"
#include "endpoint_result.hpp"
#include "modem/m141/orderwire/ale_lqa.hpp"

namespace ale_station
{

namespace
{

using ale1::Phase;
using ale1::Status;

constexpr std::uint16_t event_link_transition = 3;
constexpr std::uint16_t event_peer_lqa = 5;
constexpr std::uint16_t field_peer = 24;

[[nodiscard]] bool address_valid(const std::string_view address) noexcept
{
    return !address.empty() && address.size() <= 15U && std::all_of(address.begin(), address.end(), [](const char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); });
}

[[nodiscard]] std::string_view text_of(const std::array<char, 16>& text) noexcept
{
    return {text.data(), static_cast<std::size_t>(std::find(text.begin(), text.end(), '\0') - text.begin())};
}

void measured(ale1::Writer& out, const std::uint32_t value, const std::uint32_t last) noexcept
{
    if (value <= last)
    {
        out.boolean(true);
        out.u8(static_cast<std::uint8_t>(value));
    }
    else
    {
        out.absent();
    }
}

} // namespace

bool Endpoint::answer_permitted() const noexcept
{
    return mStorage.active->present() && mStorage.active->summary.auto_answer && tx_inhibit() == 0U && mStation.receive_phase() != ReceivePhase::stopped;
}

void Endpoint::answer_call(const Request& request, const std::uint64_t now_us) noexcept
{
    ale1::Reader in{request.payload};
    const ScopeIn scope{in.u64(), in.u64(), in.u64(), in.u64(), in.u64()};
    const std::string_view peer = in.text(15);
    const bool directed_lqa = in.boolean();

    if (!in.finished())
    {
        refuse(request, Status::invalid, "Call takes a Scope, a peer Address and a directed-LQA boolean", {});
        return;
    }

    if (!address_valid(peer) || peer == mStorage.active->summary.own_address())
    {
        settings::Errors errors;
        errors.add(field_peer, Status::invalid);
        refuse(request, Status::invalid, "the peer is 1 to 15 of A-Z and 0-9, and not this station", errors.list());
        return;
    }

    if (!check_scope(request, scope, need_epoch | need_command | need_channel))
    {
        return;
    }

    if (const std::uint16_t inhibit = tx_inhibit(); inhibit != 0U)
    {
        reply(request, Phase::rejected, (inhibit == inhibit::busy) ? Status::busy : Status::unavailable, "TX is held: read the Snapshot's inhibit");
        return;
    }

    if (!admit(request, mStation.call_blocker()))
    {
        return;
    }

    reply(request, Phase::accepted, Status::ok, {});
    mLinkCommand = {mSession, request.header, false};
    std::array<char, 16> name{};
    std::copy(peer.begin(), peer.end(), name.begin());
    mIdentity.log("control: calling %s on %u Hz%s\r\n", name.data(), static_cast<unsigned>(mStation.confirmed_hz()), directed_lqa ? " with a directed LQA request" : "");
    mStation.call(peer, directed_lqa, now_us);
    ++mSnapshotRevision;
}

void Endpoint::answer_unlink(const Request& request, const std::uint64_t now_us) noexcept
{
    ale1::Reader in{request.payload};
    const ScopeIn scope{in.u64(), in.u64(), in.u64(), in.u64(), in.u64()};

    if (!in.finished())
    {
        refuse(request, Status::invalid, "Unlink takes a Scope", {});
        return;
    }

    if (!check_scope(request, scope, need_epoch | need_command | need_link) || !admit(request, mStation.unlink_blocker()))
    {
        return;
    }

    reply(request, Phase::accepted, Status::ok, {});
    mLinkCommand = {mSession, request.header, false};
    mIdentity.log("control: ending the link\r\n");
    mStation.unlink(now_us);
    ++mSnapshotRevision;
}

// A Call completes when linked, an Unlink when its termination has gone out;
// either fails with station_failure and the reason.
void Endpoint::finish_link() noexcept
{
    const Station::SoundOutcome outcome = mStation.take_link_outcome();

    if (!outcome.done)
    {
        return;
    }

    std::array<char, 72> why{};
    std::copy_n(outcome.why.begin(), std::min(outcome.why.size(), why.size() - 1U), why.begin());
    mIdentity.log("control: %s%s%s\r\n", outcome.ok ? "link command completed" : "link command failed", outcome.ok ? "" : ": ", why.data());

    if (mLinkCommand.session != 0U && mLinkCommand.session == mSession)
    {
        reply(Request{mLinkCommand.header, {}}, outcome.ok ? Phase::completed : Phase::failed, outcome.ok ? Status::ok : Status::station_failure, outcome.why);
    }

    mLinkCommand = {};
    ++mSnapshotRevision;
}

// The station's transitions and peer reports, as events.
void Endpoint::publish_link() noexcept
{
    for (LinkTransition t = mStation.take_transition(); t.present; t = mStation.take_transition())
    {
        mIdentity.log("control: link %u -> %u (exchange %u, %s, cause %u)%s%s\r\n", static_cast<unsigned>(t.old_phase), static_cast<unsigned>(t.new_phase),
                      static_cast<unsigned>(t.exchange), (t.origin == 0U) ? "ours" : "incoming", static_cast<unsigned>(t.cause), t.diagnostic.empty() ? "" : ": ",
                      t.diagnostic.empty() ? "" : t.diagnostic.data());
        Event event{};
        event.kind = event_link_transition;
        event.transition = t;
        static_cast<void>(publish(event));
    }

    if (const PeerReport report = mStation.take_peer_report(); report.present)
    {
        mIdentity.log("control: LQA report from %s: BER code %u, SINAD %u, multipath %u\r\n", report.peer.data(), static_cast<unsigned>(report.ber),
                      static_cast<unsigned>(report.sinad), static_cast<unsigned>(report.multipath));
        Event event{};
        event.kind = event_peer_lqa;
        event.peer_report = report;
        static_cast<void>(publish(event));
    }
}

// A reception's frame (A7-0's DDR copy) to the station's link, with this
// station's receive measurement of it: the BER code from the decoder's vote
// disagreements (Table A-XIII), as modem-terminal reports it.
void Endpoint::feed_link(const rx_shared::ReceptionSlot& slot, const std::uint64_t reception_sequence) noexcept
{
    if (slot.frame_address == 0U)
    {
        return;
    }

    const auto* const frame = reinterpret_cast<const modem::m141::Ale2GReceivedFrame*>(static_cast<std::uintptr_t>(slot.frame_address));
    modem::m141::Ale2GLqaReport local{};

    if (slot.details.local_quality && slot.details.local_quality->word_count != 0U && slot.details.local_quality->mean_vote_disagreements <= modem::m141::ale_lqa_vote_maximum)
    {
        local.ber = modem::m141::ale_lqa_ber_code_for_votes(slot.details.local_quality->mean_vote_disagreements);
    }

    mStation.on_frame(*frame, slot.deliverable != 0U, local, reception_sequence, mNowUs);
}

void Endpoint::encode_link_transition(ale1::Writer& out, const LinkTransition& t) const noexcept
{
    out.u64(t.exchange);
    out.u64(t.link_epoch);
    out.u8(t.origin);
    out.u8(static_cast<std::uint8_t>(t.old_phase));
    out.u8(static_cast<std::uint8_t>(t.new_phase));
    out.text(text_of(t.peer));
    out.text(text_of(t.own));

    if (t.confirmed_hz != 0U)
    {
        out.boolean(true);
        out.u64(t.confirmed_hz);
    }
    else
    {
        out.absent();
    }

    out.boolean(t.lqa_requested);
    measured(out, t.has_local_ber ? t.local_ber : 31U, 30U);
    // The event is encoded for the session that reads it: cause 8 goes to a
    // 1.2 session, and an earlier one is told the link closed.
    out.u8(link_cause_for_minor(t.cause, mMinor));
    out.boolean(t.terminal);
    out.u16(t.status);
    out.text({t.diagnostic.data(), std::min<std::size_t>(t.diagnostic.size(), 160U)});
}

void Endpoint::encode_peer_lqa(ale1::Writer& out, const PeerReport& r) const noexcept
{
    out.u64(r.reception_sequence);
    out.u64(r.exchange);
    out.u64(r.link_epoch);
    out.text(text_of(r.peer));
    out.boolean(r.report_requested);
    measured(out, r.ber, 30U);
    measured(out, r.sinad, 30U);
    measured(out, r.multipath, 6U);
}

} // namespace ale_station
