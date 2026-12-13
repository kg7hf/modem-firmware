/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The station behind the endpoint: receive and scan (ALE1 v1.0 sections 4,
// 6 and 7).
//
// What it does today:
//   - receive: an intent the controller sets (SetReceiveEnabled, or Scan
//     start); it is "receiving" while the radio has confirmed receive.  No
//     audio reaches a decoder yet, so nothing is heard;
//   - scan: steps the radio (link/radio_tuner.hpp) through the active
//     record's selected group, in member order, dwelling dwell_ms on each
//     confirmed channel; hold stays on the current channel, resume carries on;
//     each confirmed tune advances the channel generation.  Every tune names
//     the record's parked TX frequency (VFO B, with split, while scanning);
//     when the scan stops the station ends the radio's scan preparation;
//   - sound: on a held, confirmed channel, a TWAS or TIS sounding from the
//     active record's own address, its sounding length long. The channel
//     and selected group must allow TX, and the group must allow sounding.  The modem core
//     renders it (render_client.hpp), the radio service keys on the held
//     channel, plays it and unkeys (link/radio_tuner.hpp), and the station
//     goes on holding the channel.  StopAle, Scan stop, TX disabled or a
//     controller loss cut it short, still through the unkey;
//   - calls (station_link.cpp): modem-core-full's Ale2GLinkStation, the link
//     protocol modem-terminal runs too. Call (with a directed LQA request)
//     on a held channel, or on the last confirmed channel of a stopped scan
//     while receive is on; answering a call addressed to us when automatic
//     answer is on and TX is permitted (a running scan is held while the
//     exchange lasts, then resumes; a stopped scan stays stopped and a held
//     channel stays held); Unlink sends the termination. Each leg is
//     rendered and sent like a sounding. Frames come from A7-0's decoder;
//     LinkTransition and PeerReport are taken by the endpoint as events;
//   - controller loss (section 7): policy 1 carries on; policy 2 keeps
//     receive and scan and latches a receive-only hold (TX is held); policy
//     3 stops both and latches a stop hold, remembering what was running for
//     ResumeAfterControllerLoss.
//
// A radio that drops receive, or a tune it does not confirm twice running,
// faults the scan; Scan start or StopAle clears it.
//
// Portable C++, no allocation; serviced from the endpoint's task.

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

#include "link/radio_tuner.hpp"
#include "modem/m141/link/link_station.hpp"
#include "render_client.hpp"
#include "settings.hpp"

namespace ale_station
{

// ScanPhase, ReceivePhase and HoldCause (section 4).
enum class ScanPhase : std::uint8_t
{
    stopped = 0,
    tuning = 1,
    scanning = 3,
    signal_hold = 4, // an ALE word was heard on the channel: listening, the dwell paused
    manual_hold = 5,
    faulted = 6,
};

enum class ReceivePhase : std::uint8_t
{
    stopped = 0,
    starting = 1, // enabled, the radio has not confirmed receive
    receiving = 2,
};

enum class Hold : std::uint8_t
{
    none = 0,
    controller_receive_only = 2,
    controller_stop = 3,
    runtime_fault = 5,
};

// LinkPhase (section 4).
enum class LinkPhase : std::uint8_t
{
    idle = 0,
    calling = 1,          // our call (or its acknowledgment) is on the air
    waiting_response = 2,
    responding = 3,
    waiting_ack = 4,
    linked = 5,
};

// Two of a link_transition's causes (section 9), named here because the
// endpoint reads them: the link closed without this station asking, and the
// link's inactivity timeout ran out.
inline constexpr std::uint8_t link_cause_peer_closed = 6;
inline constexpr std::uint8_t link_cause_inactivity = 8;

// The cause a session of that ALE1 minor version is sent.  Cause 8 came
// with 1.2; an earlier session is told the link closed, and the diagnostic
// says what closed it.
[[nodiscard]] constexpr std::uint8_t link_cause_for_minor(const std::uint8_t cause, const std::uint8_t session_minor) noexcept
{
    return (cause == link_cause_inactivity && session_minor < ale1::minor_link_timeout) ? link_cause_peer_closed : cause;
}

// A link_transition event's facts (section 9), captured when it happened.
struct LinkTransition
{
    bool present = false;
    std::uint64_t exchange = 0;
    std::uint64_t link_epoch = 0;
    std::uint8_t origin = 0; // 0 local, 1 incoming
    LinkPhase old_phase = LinkPhase::idle;
    LinkPhase new_phase = LinkPhase::idle;
    std::array<char, 16> peer{};
    std::array<char, 16> own{};
    std::uint32_t confirmed_hz = 0; // 0: none
    bool lqa_requested = false;
    bool has_local_ber = false;
    std::uint8_t local_ber = 0; // 0..30, when has_local_ber
    std::uint8_t cause = 0;      // 0 progress, 1 completed, 2 operator_stop, 3 controller_loss, 4 protocol_timeout, 5 device_fault, 6 peer_closed, 7 local_unlink
    bool terminal = false;
    std::uint16_t status = 0;    // ale1::Status
    std::string_view diagnostic; // a string literal
};

// A peer_lqa event's facts: the report a peer sent us in this exchange.
struct PeerReport
{
    bool present = false;
    std::uint64_t reception_sequence = 0;
    std::uint64_t exchange = 0;
    std::uint64_t link_epoch = 0;
    std::array<char, 16> peer{};
    // The report as received (Table A-XIII codes; above the last valid
    // value means not measured). Plain bytes: events live in zeroed memory.
    bool report_requested = false;
    std::uint8_t ber = 0;
    std::uint8_t sinad = 0;
    std::uint8_t multipath = 0;
};

// Inhibit reasons (section 4) the station gives.
namespace inhibit
{
inline constexpr std::uint16_t none = 0;
inline constexpr std::uint16_t radio_not_ready = 4;
inline constexpr std::uint16_t output_not_ready = 5;
inline constexpr std::uint16_t controller_loss = 7;
inline constexpr std::uint16_t policy_unconfigured = 8;
inline constexpr std::uint16_t runtime_fault = 10;
inline constexpr std::uint16_t no_channel = 11;
inline constexpr std::uint16_t busy = 12;
inline constexpr std::uint16_t station_unconfigured = 13;
} // namespace inhibit

class Station
{
public:
    // Something the endpoint publishes as a health event (section 9).
    struct Notice
    {
        bool present = false;
        std::uint8_t severity = 0; // 0 info, 1 warning, 2 fault
        std::uint16_t status = 0;  // ale1::Status
        std::uint16_t inhibit = 0;
        std::string_view diagnostic; // a string literal
    };

    // Why an action is unavailable (inhibit::none: it is available), with a
    // reason for the operator.
    struct Blocker
    {
        std::uint16_t inhibit = inhibit::none;
        std::string_view reason;
    };

    // How a sounding ended, once (take_sound_outcome()).
    struct SoundOutcome
    {
        bool done = false;
        bool ok = false;           // played and the radio back in receive
        std::string_view why;      // a string literal, or the modem core's reason
    };

    // active: the active settings record (it may change between calls).
    // render: the modem core's renderer, or nullptr where there is none.
    Station(const settings::Record* active, const radio_tuner::Tuner* tuner, RenderClient* render) noexcept : mActive{active}, mTuner{tuner}, mRender{render} {}

    // Advance the scan.  A notice, when something went wrong.
    [[nodiscard]] Notice service(std::uint64_t now_us) noexcept;

    // Commands: each is checked with the matching blocker first.
    [[nodiscard]] Blocker receive_blocker(bool enable) const noexcept;
    void set_receive(bool enable) noexcept;
    [[nodiscard]] Blocker scan_blocker(std::uint8_t action) const noexcept; // 0 start, 1 hold, 2 resume, 3 stop
    void scan(std::uint8_t action, std::uint64_t now_us) noexcept;
    // A hold admitted while a channel is being tuned waits for that channel:
    // it settles when the radio confirms it (manual hold) or fails if the scan
    // leaves the tune any other way (a fault, a stop, a resume). Each queued
    // hold ends here once; done stays false while it waits.
    [[nodiscard]] bool hold_queued() const noexcept { return mHoldQueued; }
    [[nodiscard]] SoundOutcome take_hold_outcome() noexcept;
    void stop() noexcept; // StopAle: scan and receive retired
    // ResumeAfterControllerLoss: true if a hold was cleared.
    bool resume_after_loss(std::uint64_t now_us) noexcept;
    // Sound (the endpoint checks TX permission first).
    [[nodiscard]] Blocker sound_blocker() const noexcept;
    void sound(bool invite, std::uint64_t now_us) noexcept; // invite: TIS, else TWAS
    // Cut a sounding short; it still ends through the unkey.
    void abort_sound(std::string_view why) noexcept;
    [[nodiscard]] SoundOutcome take_sound_outcome() noexcept;

    // Calls (station_link.cpp). Call and Unlink are checked with their
    // blockers first (the endpoint checks TX permission); each finishes
    // with take_link_outcome(): Call when linked or failed, Unlink when the
    // termination has gone out.
    //
    // A directed LQA call ends its own link. The call is made to exchange
    // the measurements, so once the handshake is complete and this station's
    // acknowledgment has been played and unkeyed, this station (the caller,
    // and only the caller) sends the ordinary termination, as Unlink does.
    // An ordinary call stays linked until Unlink. The station that answered
    // does nothing new: it hears the termination like any other.
    [[nodiscard]] Blocker call_blocker() const noexcept;
    void call(std::string_view peer, bool directed_lqa, std::uint64_t now_us) noexcept;
    [[nodiscard]] Blocker unlink_blocker() const noexcept;
    void unlink(std::uint64_t now_us) noexcept;
    [[nodiscard]] SoundOutcome take_link_outcome() noexcept;
    // Automatic answer: the record's auto_answer with TX permitted (the
    // endpoint sets it each service).
    void set_answer(bool enabled) noexcept { mAnswer = enabled; }
    // Whether the station may transmit now (TX permitted, no controller-loss
    // hold); the endpoint sets it each service. Only the automatic
    // termination after a directed LQA call reads it: nothing is keyed
    // without an operator's command while TX is off.
    void set_tx_permitted(bool permitted) noexcept { mTxPermitted = permitted; }
    // A frame A7-0 assembled (deliverable: complete, or intact with only its
    // leading repeat lost), with this station's receive measurement of it and
    // the reception event that carried it.
    void on_frame(const modem::m141::Ale2GReceivedFrame& frame, bool deliverable, const modem::m141::Ale2GLqaReport& local, std::uint64_t reception_sequence,
                  std::uint64_t now_us) noexcept;
    [[nodiscard]] LinkTransition take_transition() noexcept;
    [[nodiscard]] PeerReport take_peer_report() noexcept;
    [[nodiscard]] LinkPhase link_phase() const noexcept;
    [[nodiscard]] std::string_view link_peer() const noexcept { return mLink.peer(); }
    [[nodiscard]] std::uint64_t exchange() const noexcept { return mExchange; } // 0: none
    [[nodiscard]] std::uint64_t link_epoch() const noexcept { return mLinkEpoch; }
    [[nodiscard]] const std::optional<modem::m141::Ale2GLqaReport>& peer_lqa() const noexcept { return mPeerLqa; }

    // The authority was lost: apply the active loss policy.
    [[nodiscard]] Notice controller_lost(std::uint64_t now_us) noexcept;

    // State, for the Snapshot.
    // Nothing is in progress: the scan is stopped or faulted, no exchange or
    // link is up and nothing is being transmitted. A stopped scan can carry
    // a call, so the scan's phase alone does not say this; the settings and
    // the radio setup may change only when it is true.
    [[nodiscard]] bool idle() const noexcept { return scan_idle() && mSound == Sound::none && mLink.state() == modem::m141::Ale2GLinkState::idle; }
    [[nodiscard]] ScanPhase scan_phase() const noexcept { return mScan; }
    [[nodiscard]] ReceivePhase receive_phase() const noexcept;
    [[nodiscard]] Hold hold() const noexcept { return mHold; }
    [[nodiscard]] bool radio_attached() const noexcept { return mTuner != nullptr; }
    [[nodiscard]] bool radio_ready() const noexcept { return mTuner != nullptr && mTuner->ready(); }
    // A transmission can be rendered and sent: the modem core's renderer is
    // up and the radio's audio OUT runs.
    [[nodiscard]] bool transmit_ready() const noexcept
    {
        return mRender != nullptr && mRender->ready() && mTuner != nullptr && mTuner->can_transmit();
    }
    [[nodiscard]] bool sounding() const noexcept { return mSound != Sound::none; }
    [[nodiscard]] bool has_channel() const noexcept { return mConfirmedHz != 0U; }
    [[nodiscard]] std::uint8_t channel_index() const noexcept { return mChannel; }
    [[nodiscard]] std::uint32_t requested_hz() const noexcept { return mScan == ScanPhase::tuning ? mRequestedHz : 0U; }
    [[nodiscard]] std::uint32_t confirmed_hz() const noexcept { return mConfirmedHz; }
    [[nodiscard]] std::uint64_t channel_generation() const noexcept { return mChannelGeneration; }
    [[nodiscard]] std::string_view detail() const noexcept { return mDetail; }

    // Changes whenever anything above changes.
    [[nodiscard]] std::uint64_t changes() const noexcept { return mChanges; }

private:
    enum class Sound : std::uint8_t
    {
        none,
        rendering,    // the modem core is rendering it
        transmitting, // the radio service has it (or is to be given it)
    };

    // What a transmission (Sound) is for: a sounding, or a link station leg.
    enum class Purpose : std::uint8_t
    {
        sounding,
        link,
    };

    [[nodiscard]] Notice service_sound(std::uint64_t now_us) noexcept;
    [[nodiscard]] Notice finish_sound(bool ok, std::string_view why, std::uint64_t now_us) noexcept;

    // The link (station_link.cpp).
    void configure_link() noexcept;
    void consume(modem::m141::Ale2GLinkEvent event, std::uint64_t now_us) noexcept;
    void start_leg(std::uint64_t now_us) noexcept;
    void leg_done(bool ok, std::string_view why, std::uint64_t now_us) noexcept;
    void service_link(std::uint64_t now_us) noexcept;
    void service_auto_unlink(std::uint64_t now_us) noexcept;
    [[nodiscard]] bool begin_termination(std::string_view detail, std::uint64_t now_us) noexcept;
    void note_phase(std::uint8_t cause, std::uint16_t status, std::string_view why) noexcept;
    void end_link(std::uint8_t cause, std::string_view why) noexcept; // a local stop: release, settle the outcome
    void begin_exchange(std::uint8_t origin, bool lqa_requested, std::uint8_t local_ber) noexcept;
    void settle_link(bool ok, std::string_view why) noexcept;
    [[nodiscard]] bool channel_allows_tx() const noexcept;
    // The scan is not running: stopped, or faulted.
    [[nodiscard]] bool scan_idle() const noexcept { return mScan == ScanPhase::stopped || mScan == ScanPhase::faulted; }
    // A transmission, an exchange or a link is in progress (busy), or none.
    [[nodiscard]] Blocker exchange_blocker() const noexcept;
    // The station is staying on a confirmed channel the plan still names
    // (none), or why it is not: the channel a call goes out on.
    [[nodiscard]] Blocker channel_blocker() const noexcept;
    void tune_member(std::uint8_t member) noexcept;
    void fault(std::string_view why) noexcept;
    void set_detail(std::string_view detail) noexcept;
    // The scan left the radio: its preparation is to be ended (the tuner's
    // end_scan), as soon as the tuner takes it.
    void owe_end_scan() noexcept;
    [[nodiscard]] std::uint32_t next_request() noexcept;

    [[nodiscard]] const settings::Summary& plan() const noexcept { return mActive->summary; }

    const settings::Record* mActive;
    const radio_tuner::Tuner* mTuner;
    RenderClient* mRender;

    bool mReceive = false;
    ScanPhase mScan = ScanPhase::stopped;
    Hold mHold = Hold::none;
    std::uint8_t mMember = 0;  // position in the selected group
    std::uint8_t mChannel = 0; // its channel index
    std::uint32_t mRequestedHz = 0;
    std::uint32_t mConfirmedHz = 0; // 0: no confirmed channel
    std::uint64_t mChannelGeneration = 0;
    std::uint32_t mTuneRequest = 0;
    bool mTuneSent = false;
    std::uint8_t mTuneFailures = 0;
    std::uint64_t mTuneStartUs = 0;
    std::uint64_t mDwellUntilUs = 0;
    bool mDwellReset = false; // start the dwell clock on the next service
    // The signal hold: the dwell left when it began, when it ends unless
    // another word comes, and A7-0's accepted-word count as last seen.
    std::uint64_t mDwellLeftUs = 0;
    std::uint64_t mSignalUntilUs = 0;
    std::uint32_t mWordsSeen = 0;
    void watch_signal(std::uint64_t now_us) noexcept;
    bool mEndScanOwed = false; // a stopped scan's end_scan not yet taken by the tuner

    // The sounding in progress.
    Sound mSound = Sound::none;
    std::uint32_t mSoundRequest = 0;
    bool mSoundSent = false;
    std::uint64_t mSoundStartUs = 0;
    std::uint64_t mSoundDeadlineUs = 0;
    const std::int16_t* mSoundSamples = nullptr;
    std::uint32_t mSoundCount = 0;
    std::string_view mSoundAbort; // why it is being cut short; empty: it is not
    SoundOutcome mSoundOutcome{};
    bool mHoldQueued = false;     // a hold waits for the channel being tuned
    SoundOutcome mHoldOutcome{};  // how a queued hold ended, once

    Purpose mPurpose = Purpose::sounding;

    // The link: the core's station, and what the endpoint reads of it.
    modem::m141::Ale2GLinkStation mLink{};
    std::array<char, 16> mLinkOwn{}; // the address it is configured with; empty: not configured
    std::uint8_t mLinkMembers = 0;   // the scan set it sized its scanning call for
    std::uint32_t mLinkTimeoutS = 0; // the inactivity timeout it is configured with
    bool mAnswer = false;
    std::uint64_t mExchange = 0;     // the exchange in progress; 0: none
    std::uint64_t mLastExchange = 0;
    std::uint64_t mLinkEpoch = 0;
    std::uint8_t mExchangeOrigin = 0;
    bool mLqaRequested = false;
    std::uint8_t mLocalBer = 31;
    LinkPhase mLastPhase = LinkPhase::idle;
    std::array<LinkTransition, 4> mTransitions{};
    std::uint8_t mTransitionHead = 0;
    std::uint8_t mTransitionCount = 0;
    PeerReport mPeerReport{};
    std::optional<modem::m141::Ale2GLqaReport> mPeerLqa{};
    SoundOutcome mLinkOutcome{};
    bool mLinkCommand = false;       // a Call or Unlink awaits its outcome
    bool mUnlinking = false;
    bool mResumeScanAfterLink = false;
    // The directed LQA call's own termination.
    bool mTxPermitted = false;            // set_tx_permitted()
    bool mAutoUnlink = false;             // the exchange in progress is our directed LQA call
    bool mAutoUnlinkDue = false;          // it linked: the termination goes out when the transmit path is free
    bool mAutoUnlinking = false;          // that termination is on the air
    std::uint64_t mAutoUnlinkSinceUs = 0; // when it linked
    std::uint64_t mLinkNowUs = 0;

    // What policy 3 stopped, for ResumeAfterControllerLoss.
    bool mLostReceive = false;
    bool mLostScan = false;

    std::string_view mDetail = "stopped";
    std::uint64_t mChanges = 1;
};

} // namespace ale_station
