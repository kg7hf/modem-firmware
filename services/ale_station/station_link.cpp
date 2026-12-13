/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The station's calls (station.hpp): modem-core-full's Ale2GLinkStation, the
// 2G ALE link protocol (MIL-STD-188-141D A.5.5) modem-terminal runs as well,
// driven the way modem-terminal's link controller drives it.
//
// The core decides what to send and when (the three-way handshake, the
// directed LQA request and report, the termination, the reply windows); this
// file decides whether the station may (TX permitted, a TX-eligible
// confirmed channel, automatic answer on for an incoming call) and does the
// sending: each leg the core asks for is rendered by A7-0 and keyed, played
// and unkeyed by the radio service, like a sounding, and only then reported
// back with on_transmit_complete().
//
// The core's own rule for answering is the safety rule that matters: only a
// call addressed exactly to this station that invites a response (TIS) is
// answered; a sounding, or anybody else's call, never is. The frames come
// from A7-0's decoder, which marks an intact addressed frame that lost only
// its leading repeat deliverable (a scanning receiver joins most calls that
// way); everything else this station's link never sees.

#include <algorithm>
#include <string_view>

#include "ale1_wire.hpp"
#include "station.hpp"

namespace ale_station
{

#if !CONTROL_RECEPTIONS

// A board whose modem core decodes no receptions (the EVK today) hears no
// frames, so it makes no calls: Call and Unlink are not advertised, and
// these keep the link station's code out of its image.
bool Station::channel_allows_tx() const noexcept { return false; }
void Station::configure_link() noexcept {}
Station::Blocker Station::call_blocker() const noexcept { return {inhibit::radio_not_ready, "this board makes no calls"}; }
void Station::call(std::string_view, bool, std::uint64_t) noexcept { mLinkOutcome = {true, false, "this board makes no calls"}; }
Station::Blocker Station::unlink_blocker() const noexcept { return {inhibit::busy, "no link to end"}; }
void Station::unlink(std::uint64_t) noexcept { mLinkOutcome = {true, false, "no link to end"}; }
Station::SoundOutcome Station::take_link_outcome() noexcept
{
    const SoundOutcome outcome = mLinkOutcome;
    mLinkOutcome = {};
    return outcome;
}
void Station::settle_link(bool, std::string_view) noexcept {}
void Station::begin_exchange(std::uint8_t, bool, std::uint8_t) noexcept {}
void Station::on_frame(const modem::m141::Ale2GReceivedFrame&, bool, const modem::m141::Ale2GLqaReport&, std::uint64_t, std::uint64_t) noexcept {}
void Station::consume(modem::m141::Ale2GLinkEvent, std::uint64_t) noexcept {}
void Station::start_leg(std::uint64_t) noexcept {}
void Station::leg_done(bool, std::string_view, std::uint64_t) noexcept {}
void Station::service_link(std::uint64_t) noexcept {}
void Station::service_auto_unlink(std::uint64_t) noexcept {}
bool Station::begin_termination(std::string_view, std::uint64_t) noexcept
{
    return false;
}
void Station::end_link(std::uint8_t, std::string_view) noexcept {}
void Station::note_phase(std::uint8_t, std::uint16_t, std::string_view) noexcept {}
LinkTransition Station::take_transition() noexcept { return {}; }
PeerReport Station::take_peer_report() noexcept { return {}; }
LinkPhase Station::link_phase() const noexcept { return LinkPhase::idle; }

#else

namespace
{

using modem::m141::Ale2GLinkAbort;
using modem::m141::Ale2GLinkAction;
using modem::m141::Ale2GLinkEvent;
using modem::m141::Ale2GLinkState;

constexpr std::uint8_t cause_progress = 0;
constexpr std::uint8_t cause_completed = 1;
constexpr std::uint8_t cause_protocol_timeout = 4;
constexpr std::uint8_t cause_device_fault = 5;
constexpr std::uint8_t cause_peer_closed = 6;
constexpr std::uint8_t cause_local_unlink = 7;
constexpr std::uint8_t cause_inactivity = ale_station::link_cause_inactivity;
constexpr std::uint8_t ber_not_measured = 31;

// A directed LQA call's own termination. It follows this station's
// acknowledgment by at least one frame gap, five redundant words (Tlww), the
// silence a receiver needs to close one frame before it can take the next:
// the peer must read the acknowledgment and the termination as two frames.
// After the gap it may wait this long for the transmit path (the radio back
// in receive, the renderer free). Past that the station stays linked and
// says so; Unlink still works.
constexpr std::uint64_t auto_unlink_gap_us = 5U * 392'000U;
constexpr std::uint64_t auto_unlink_wait_us = 5'000'000;

[[nodiscard]] std::uint32_t milliseconds(const std::uint64_t now_us) noexcept
{
    return static_cast<std::uint32_t>(now_us / 1000U); // wraps every 49 days; the core compares differences
}

[[nodiscard]] bool individual_address(const std::string_view address) noexcept
{
    return !address.empty() && address.size() <= modem::m141::ale_max_address_characters &&
           std::all_of(address.begin(), address.end(), [](const char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); });
}

[[nodiscard]] LinkPhase phase_of(const Ale2GLinkState state) noexcept
{
    switch (state)
    {
    case Ale2GLinkState::idle:
        return LinkPhase::idle;
    case Ale2GLinkState::calling:
    case Ale2GLinkState::acknowledging: // our acknowledgment on the air: still our leg
        return LinkPhase::calling;
    case Ale2GLinkState::awaiting_response:
    case Ale2GLinkState::awaiting_replies:
        return LinkPhase::waiting_response;
    case Ale2GLinkState::responding:
    case Ale2GLinkState::awaiting_slot:
        return LinkPhase::responding;
    case Ale2GLinkState::awaiting_ack:
        return LinkPhase::waiting_ack;
    case Ale2GLinkState::linked:
        return LinkPhase::linked;
    }

    return LinkPhase::idle;
}

void copy_text(std::array<char, 16>& to, const std::string_view text) noexcept
{
    to = {};
    std::copy_n(text.begin(), std::min(text.size(), to.size() - 1U), to.begin());
}

} // namespace

bool Station::channel_allows_tx() const noexcept
{
    return mActive->present() && has_channel() && plan().channel_allows_tx(mChannel);
}

// Own address, the scanning call's length and the link inactivity timeout,
// whenever they change and no exchange is running: the core sizes a call for
// the scan set (A.5.2.5.1) and runs the timeout itself (A.5.5.3.5.2). The
// station keeps no timer of its own. A link that is up keeps the timeout it
// started with; the endpoint takes new settings only on an idle station.
void Station::configure_link() noexcept
{
    if (!mActive->present() || mLink.state() != Ale2GLinkState::idle)
    {
        return;
    }

    const std::string_view own = plan().own_address();
    const std::uint8_t members = std::max<std::uint8_t>(plan().members, 1U);

    const std::uint32_t timeout_s = std::min(plan().link_timeout_s, settings::max_link_timeout_s);

    if (std::string_view{mLinkOwn.data()} == own && mLinkMembers == members && mLinkTimeoutS == timeout_s)
    {
        return;
    }

    modem::m141::Ale2GLinkTiming timing{};
    timing.scanning_words = modem::m141::ale_scanning_call_words_for_channels(members);
    timing.wait_for_activity_ms = timeout_s * 1'000U; // 0: the core's timer is off

    if (individual_address(own) && mLink.configure(own, timing).is_ok())
    {
        copy_text(mLinkOwn, own);
        mLinkMembers = members;
        mLinkTimeoutS = timeout_s;
    }
    else
    {
        mLinkOwn = {};
    }
}

// Whether a call may start now. The channel is one the station is staying on
// (channel_blocker()): a held channel, or the last confirmed channel of a
// stopped scan with receive on. A stopped scan is not started or held to make
// the call, and it is still stopped when the exchange or the link ends. The
// endpoint has checked TX permission and the controller-loss hold before
// this (Endpoint::tx_inhibit()), for the Snapshot and for the command alike.
Station::Blocker Station::call_blocker() const noexcept
{
    if (const Blocker busy = exchange_blocker(); busy.inhibit != inhibit::none)
    {
        return busy;
    }

    if (const Blocker channel = channel_blocker(); channel.inhibit != inhibit::none)
    {
        return channel;
    }

    if (!channel_allows_tx())
    {
        return {inhibit::no_channel, "the channel, or its group, does not allow TX"};
    }

    if (!individual_address(plan().own_address()))
    {
        return {inhibit::station_unconfigured, "the station has no individual own address"};
    }

    if (!radio_ready())
    {
        return {inhibit::radio_not_ready, "the radio has not confirmed receive"};
    }

    if (!transmit_ready())
    {
        return {inhibit::output_not_ready, "the modem core's renderer or the radio's audio is not ready"};
    }

    return {};
}

void Station::call(const std::string_view peer, const bool directed_lqa, const std::uint64_t now_us) noexcept
{
    mLinkNowUs = now_us;
    configure_link();
    mLinkCommand = true;
    mUnlinking = false;

    if (!individual_address(peer) || peer == plan().own_address())
    {
        settle_link(false, "the peer must be another individual address");
        return;
    }

    modem::m141::Ale2GLqaReport request{};
    request.report_requested = directed_lqa;
    mLink.set_lqa_report(request);
    const auto begun = mLink.begin_call(peer, milliseconds(now_us));

    if (!begun)
    {
        settle_link(false, "the link station refused the call");
        return;
    }

    begin_exchange(0U, directed_lqa, ber_not_measured);
    set_detail(directed_lqa ? "calling, with a directed LQA request" : "calling");
    consume(begun.value(), now_us);
}

Station::Blocker Station::unlink_blocker() const noexcept
{
    if (mLink.state() != Ale2GLinkState::linked)
    {
        return {inhibit::busy, "no link to end"};
    }

    if (mSound != Sound::none)
    {
        return {inhibit::busy, "a transmission is in progress"};
    }

    if (!transmit_ready())
    {
        return {inhibit::output_not_ready, "the modem core's renderer or the radio's audio is not ready"};
    }

    return {};
}

void Station::unlink(const std::uint64_t now_us) noexcept
{
    mLinkNowUs = now_us;
    mLinkCommand = true;
    mAutoUnlinkDue = false; // the operator's Unlink is the termination

    if (!begin_termination("ending the link", now_us))
    {
        settle_link(false, "the link station refused the termination");
    }
}

// The core's termination frame (A.5.5.3.5), sent like any other leg; the
// link drops when it has gone out (leg_done()).
bool Station::begin_termination(const std::string_view detail, const std::uint64_t now_us) noexcept
{
    const auto termination = mLink.terminate_link();

    if (!termination)
    {
        return false;
    }

    mUnlinking = true;
    set_detail(detail);
    consume(termination.value(), now_us);
    return true;
}

// The termination a directed LQA call owes once it has linked. It waits one
// frame gap and then for the transmit path, never for the peer: the
// acknowledgment has already been played and unkeyed when the core reports
// the link.
//
// mTxPermitted is the operator's and the controller's decision alone
// (tx_policy.hpp): TX switched off or a controller-loss hold cancels the
// termination for good. A transmit path that is not ready at this moment is
// not that: the termination waits for it, auto_unlink_wait_us after the gap
// and no longer. Past that bound nothing is keyed, not even on a turn that
// finds the path ready. It is tried once; when it cannot be started the
// station stays linked, like any link, and says why.
void Station::service_auto_unlink(const std::uint64_t now_us) noexcept
{
    if (!mAutoUnlinkDue)
    {
        return;
    }

    if (mLink.state() != Ale2GLinkState::linked)
    {
        mAutoUnlinkDue = false; // the peer, or a local stop, ended it first
        return;
    }

    if (!mTxPermitted)
    {
        mAutoUnlinkDue = false;
        set_detail("linked: TX is off, so the LQA link was not ended; use Unlink");
        return;
    }

    const std::uint64_t waited_us = now_us - mAutoUnlinkSinceUs;

    if (waited_us < auto_unlink_gap_us)
    {
        return;
    }

    // The bound comes first: a turn later than it keys nothing, whatever
    // the transmit path says by then.
    if (waited_us > auto_unlink_gap_us + auto_unlink_wait_us)
    {
        mAutoUnlinkDue = false;
        set_detail("linked: the LQA link could not be ended; use Unlink");
        return;
    }

    if (unlink_blocker().inhibit != inhibit::none)
    {
        return; // the transmit path is busy or not ready yet: wait, inside the bound
    }

    mAutoUnlinkDue = false;
    mAutoUnlinking = true;

    if (!begin_termination(mPeerLqa ? "LQA exchange complete; ending the link" : "no LQA report from the peer; ending the link", now_us))
    {
        mAutoUnlinking = false;
        set_detail("linked: the LQA link could not be ended; use Unlink");
    }
}

Station::SoundOutcome Station::take_link_outcome() noexcept
{
    const SoundOutcome outcome = mLinkOutcome;
    mLinkOutcome = {};
    return outcome;
}

void Station::settle_link(const bool ok, const std::string_view why) noexcept
{
    if (mLinkCommand)
    {
        mLinkOutcome = {true, ok, why};
        mLinkCommand = false;
    }
}

void Station::begin_exchange(const std::uint8_t origin, const bool lqa_requested, const std::uint8_t local_ber) noexcept
{
    mExchange = ++mLastExchange;
    mExchangeOrigin = origin;
    mLqaRequested = lqa_requested;
    mAutoUnlink = (origin == 0U) && lqa_requested; // our own directed LQA call ends its own link
    mAutoUnlinkDue = false;
    mAutoUnlinking = false;
    mLocalBer = local_ber;
    mPeerLqa.reset();
    ++mChanges;
}

void Station::on_frame(const modem::m141::Ale2GReceivedFrame& frame, const bool deliverable, const modem::m141::Ale2GLqaReport& local, const std::uint64_t reception_sequence,
                       const std::uint64_t now_us) noexcept
{
    mLinkNowUs = now_us;

    if (!deliverable || mSound != Sound::none || !has_channel())
    {
        return; // not a whole frame, or not while this station transmits
    }

    const auto* const origin = frame.origin();
    const auto* const destination = frame.destination();

    if (!frame.concluded || frame.group_call || frame.aqc || frame.overflow_elements != 0U || origin == nullptr || !origin->complete() || !individual_address(origin->view()))
    {
        return;
    }

    const bool idle_link = mLink.state() == Ale2GLinkState::idle;

    if (idle_link)
    {
        configure_link();

        // An incoming call: answered only when allowed, and only one addressed
        // exactly to us that invites a response (the core checks again).
        if (!mAnswer || !channel_allows_tx() || !transmit_ready() || mLinkOwn[0] == '\0' || !frame.invites_response || destination == nullptr || !destination->complete() ||
            destination->view() != std::string_view{mLinkOwn.data()})
        {
            return;
        }
    }
    else if (origin->view() != mLink.peer())
    {
        return; // somebody else: not this exchange
    }

    const std::uint8_t local_ber = (local.ber <= modem::m141::ale_lqa_ber_saturated) ? static_cast<std::uint8_t>(local.ber) : ber_not_measured;
    mLink.set_lqa_report(local); // what a response or acknowledgment reports, when asked
    const Ale2GLinkEvent event = mLink.on_frame(frame, milliseconds(now_us));

    if (idle_link)
    {
        if (mLink.state() == Ale2GLinkState::idle)
        {
            return; // the core did not take it
        }

        // Answering: the exchange holds the channel. A running scan is held
        // for it and resumes after; a stopped scan stays stopped and a held
        // channel stays held, so the station ends where the operator left it.
        // The caller's LQA request: by now the core has put our report in the
        // response (report_owed is spent), so it is read from the caller's CMD.
        const bool requested = mLink.lqa_report_owed() || (mLink.has_peer_lqa_report() && mLink.peer_lqa_report().report_requested);
        begin_exchange(1U, requested, local_ber);
        mResumeScanAfterLink = (mScan == ScanPhase::scanning || mScan == ScanPhase::signal_hold);

        if (mResumeScanAfterLink)
        {
            mScan = ScanPhase::manual_hold;
        }

        set_detail("answering a call");
    }
    else
    {
        mLocalBer = local_ber;
    }

    if (mLink.has_peer_lqa_report() && !mPeerLqa)
    {
        mPeerLqa = mLink.peer_lqa_report();
        mPeerReport = {};
        mPeerReport.present = true;
        mPeerReport.reception_sequence = reception_sequence;
        mPeerReport.exchange = mExchange;
        mPeerReport.link_epoch = mLinkEpoch;
        copy_text(mPeerReport.peer, mLink.peer());
        mPeerReport.report_requested = mPeerLqa->report_requested;
        mPeerReport.ber = static_cast<std::uint8_t>(std::min<std::uint32_t>(mPeerLqa->ber, 31U));
        mPeerReport.sinad = static_cast<std::uint8_t>(std::min<std::uint32_t>(mPeerLqa->sinad, 31U));
        mPeerReport.multipath = static_cast<std::uint8_t>(std::min<std::uint32_t>(mPeerLqa->multipath, 7U));
        ++mChanges;
    }

    consume(event, now_us);
}

void Station::consume(const Ale2GLinkEvent event, const std::uint64_t now_us) noexcept
{
    switch (event.action)
    {
    case Ale2GLinkAction::transmit:
        note_phase(cause_progress, 0U, {});
        start_leg(now_us);
        return;

    case Ale2GLinkAction::linked:
        ++mLinkEpoch;
        set_detail("linked");
        note_phase(cause_completed, 0U, {});
        settle_link(true, {});

        // Our directed LQA call: the core reports the link only after our
        // acknowledgment, the last leg of the exchange, has been played and
        // unkeyed. The termination follows from service_link().
        if (mAutoUnlink)
        {
            mAutoUnlink = false;
            mAutoUnlinkDue = true;
            mAutoUnlinkSinceUs = now_us;

            if (!mPeerLqa)
            {
                set_detail("linked; the peer sent no LQA report");
            }
        }

        return;

    case Ale2GLinkAction::aborted:
    {
        const bool timed_out = event.abort_reason == Ale2GLinkAbort::response_timeout || event.abort_reason == Ale2GLinkAbort::acknowledgment_timeout;
        const std::string_view why = (event.abort_reason == Ale2GLinkAbort::response_timeout)         ? "no response to the call"
                                     : (event.abort_reason == Ale2GLinkAbort::acknowledgment_timeout) ? "the caller did not acknowledge"
                                     : (event.abort_reason == Ale2GLinkAbort::wrong_conclusion)       ? "the peer's reply had the wrong conclusion"
                                                                                                      : "the peer's address was unusable";
        set_detail(why);
        note_phase(timed_out ? cause_protocol_timeout : cause_device_fault, static_cast<std::uint16_t>(ale1::Status::station_failure), why);
        settle_link(false, why);
        return;
    }

    case Ale2GLinkAction::link_ended:
    {
        // The core's inactivity timer (Twa, A.5.5.3.5.2): no ALE traffic with
        // the peer for the timeout, so the core left the link. Nothing was
        // sent and nothing is sent here; the peer's own timer ends its side.
        // A termination of ours that was still waiting for its gap is dropped
        // with the link. The scan a link interrupted resumes in service_link(),
        // a held or stopped channel stays as it was, as after a peer's
        // termination.
        constexpr std::string_view why = "link ended: no ALE traffic within the inactivity timeout";
        mAutoUnlinkDue = false;
        set_detail(why);
        note_phase(cause_inactivity, 0U, why);
        return;
    }

    default:
        break;
    }

    // A peer's termination drops the link with no action of ours.
    note_phase(mLink.state() == Ale2GLinkState::idle ? cause_peer_closed : cause_progress, 0U, {});
}

// One leg the core asked for: its outgoing frame, rendered by A7-0 (a call
// as a scanning call filling the call-scan length), then sent like a sounding.
void Station::start_leg(const std::uint64_t now_us) noexcept
{
    const auto words = mLink.outgoing().words();
    const std::size_t scanning = mLink.outgoing_scanning_words();
    // Our own call needs what Call checked; an incoming exchange's response
    // needs automatic answer still on (a termination is always allowed).
    const bool permitted = channel_allows_tx() && transmit_ready() && (mExchangeOrigin == 0U || mAnswer || mUnlinking);

    if (!permitted || mRender == nullptr ||
        !mRender->request_frame(words, static_cast<std::uint32_t>(scanning), (scanning != 0U) ? plan().call_scan_s : 0U))
    {
        leg_done(false, permitted ? "the frame could not be handed to the modem core" : "TX is no longer permitted on this channel", now_us);
        return;
    }

    mPurpose = Purpose::link;
    mSound = Sound::rendering;
    mSoundSent = false;
    mSoundStartUs = now_us;
    mSoundAbort = {};
    ++mChanges;
}

// A leg finished: played and unkeyed (the core moves on), or not (the
// exchange is abandoned here; the radio is already back in receive).
void Station::leg_done(const bool ok, const std::string_view why, const std::uint64_t now_us) noexcept
{
    if (mLink.state() == Ale2GLinkState::idle)
    {
        settle_link(ok, why); // a local stop already ended it
        return;
    }

    if (!ok)
    {
        mLink.release();
        mUnlinking = false;
        mAutoUnlinking = false;
        set_detail(why);
        note_phase(cause_device_fault, static_cast<std::uint16_t>(ale1::Status::station_failure), why);
        settle_link(false, why);
        return;
    }

    const bool was_unlinking = mUnlinking;
    const Ale2GLinkEvent event = mLink.on_transmit_complete(milliseconds(now_us));

    if (was_unlinking && mLink.state() == Ale2GLinkState::idle)
    {
        mUnlinking = false;
        // A call that asked for a report and got none says so: its ending
        // is not evidence of a measurement.
        set_detail(!mAutoUnlinking ? "link ended" : (mPeerLqa ? "link ended after the LQA exchange" : "link ended; the peer sent no LQA report"));
        mAutoUnlinking = false;
        note_phase(cause_local_unlink, 0U, {});
        settle_link(true, {});
        return;
    }

    consume(event, now_us);
}

// Each service: the core's reply windows, and the scan back after an
// exchange that interrupted it.
void Station::service_link(const std::uint64_t now_us) noexcept
{
    mLinkNowUs = now_us;

    if (mLink.state() != Ale2GLinkState::idle)
    {
        consume(mLink.on_tick(milliseconds(now_us)), now_us);
        service_auto_unlink(now_us);
        return;
    }

    mAutoUnlinkDue = false;
    configure_link();

    if (mResumeScanAfterLink && mScan == ScanPhase::manual_hold)
    {
        mResumeScanAfterLink = false;
        mScan = ScanPhase::scanning;
        mDwellReset = true;
        set_detail("scanning (after the call)");
    }
}

// A local stop (StopAle, Scan stop, controller loss): the exchange is
// forgotten here; a leg on the air is cut short by the caller's abort.
void Station::end_link(const std::uint8_t cause, const std::string_view why) noexcept
{
    mResumeScanAfterLink = false;

    if (mLink.state() == Ale2GLinkState::idle)
    {
        return;
    }

    mLink.release();
    mUnlinking = false;
    mAutoUnlink = false;
    mAutoUnlinkDue = false;
    mAutoUnlinking = false;
    note_phase(cause, static_cast<std::uint16_t>(ale1::Status::station_failure), why);
    settle_link(false, why);
}

// A link_transition for every change of the mapped phase; the one back to
// idle is the exchange's terminal event.
void Station::note_phase(const std::uint8_t cause, const std::uint16_t status, const std::string_view why) noexcept
{
    const LinkPhase phase = phase_of(mLink.state());

    if (phase == mLastPhase)
    {
        return;
    }

    LinkTransition& t = mTransitions[(mTransitionHead + mTransitionCount) % mTransitions.size()];

    if (mTransitionCount == mTransitions.size())
    {
        mTransitionHead = static_cast<std::uint8_t>((mTransitionHead + 1U) % mTransitions.size()); // the oldest is dropped
    }
    else
    {
        ++mTransitionCount;
    }

    t = {};
    t.present = true;
    t.exchange = mExchange;
    t.link_epoch = mLinkEpoch;
    t.origin = mExchangeOrigin;
    t.old_phase = mLastPhase;
    t.new_phase = phase;
    copy_text(t.peer, mLink.peer());
    copy_text(t.own, std::string_view{mLinkOwn.data()});
    t.confirmed_hz = mConfirmedHz;
    t.lqa_requested = mLqaRequested;
    t.has_local_ber = mLocalBer <= modem::m141::ale_lqa_ber_saturated;
    t.local_ber = t.has_local_ber ? mLocalBer : 0U;
    t.cause = cause;
    t.terminal = phase == LinkPhase::idle;
    t.status = status;
    t.diagnostic = why;
    mLastPhase = phase;

    if (phase == LinkPhase::idle)
    {
        if (mLinkEpoch != 0U && t.old_phase == LinkPhase::linked)
        {
            ++mLinkEpoch; // the link retired
        }

        mExchange = 0;
    }

    ++mChanges;
}

LinkTransition Station::take_transition() noexcept
{
    if (mTransitionCount == 0U)
    {
        return {};
    }

    const LinkTransition t = mTransitions[mTransitionHead];
    mTransitionHead = static_cast<std::uint8_t>((mTransitionHead + 1U) % mTransitions.size());
    --mTransitionCount;
    return t;
}

PeerReport Station::take_peer_report() noexcept
{
    const PeerReport report = mPeerReport;
    mPeerReport = {};
    return report;
}

LinkPhase Station::link_phase() const noexcept
{
    return phase_of(mLink.state());
}

#endif // CONTROL_RECEPTIONS

} // namespace ale_station
