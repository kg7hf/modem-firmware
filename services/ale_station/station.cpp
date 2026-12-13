/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The station: receive and scan (station.hpp).

#include "station.hpp"

#include "ale1_wire.hpp"
#include "link/rx_shared.hpp"

namespace ale_station
{

namespace
{

constexpr std::uint64_t tune_timeout_us = 5'000'000;    // the radio service answers well inside this
constexpr std::uint64_t signal_hold_us = 5U * 392'000U; // one frame gap: five redundant words (Tlww), as modem-terminal
constexpr std::uint8_t tune_attempts = 2;
constexpr std::uint64_t render_timeout_us = 10'000'000;  // a 60 s sounding renders in about 1.2 s
constexpr std::uint64_t transmit_margin_us = 10'000'000; // keying, the drain and the unkey around the audio
constexpr std::uint8_t severity_warning = 1;
constexpr std::uint8_t severity_fault = 2;

} // namespace

ReceivePhase Station::receive_phase() const noexcept
{
    if (!mReceive)
    {
        return ReceivePhase::stopped;
    }

    return radio_ready() ? ReceivePhase::receiving : ReceivePhase::starting;
}

Station::Notice Station::service(const std::uint64_t now_us) noexcept
{
    // A sounding owns the radio until it ends: no scan steps, no end_scan,
    // and the radio is not in receive while it transmits.
    if (mSound != Sound::none)
    {
        return service_sound(now_us);
    }

    service_link(now_us);

    if (mLink.state() != modem::m141::Ale2GLinkState::idle)
    {
        return {}; // an exchange holds the channel
    }

    if (mEndScanOwed && scan_idle() && mTuner != nullptr && mTuner->end_scan(next_request()))
    {
        mEndScanOwed = false;
    }

    if (scan_idle() || mScan == ScanPhase::manual_hold)
    {
        if (mScan == ScanPhase::manual_hold && !radio_ready())
        {
            fault("the radio lost receive; the scan stopped");
            return {true, severity_fault, static_cast<std::uint16_t>(ale1::Status::station_failure), inhibit::radio_not_ready, mDetail};
        }

        return {};
    }

    if (!radio_ready())
    {
        fault("the radio lost receive; the scan stopped");
        return {true, severity_fault, static_cast<std::uint16_t>(ale1::Status::station_failure), inhibit::radio_not_ready, mDetail};
    }

    const settings::Summary& p = plan();

    if (mScan == ScanPhase::scanning || mScan == ScanPhase::signal_hold)
    {
        watch_signal(now_us);
    }

    if (mScan == ScanPhase::signal_hold)
    {
        return {};
    }

    if (mScan == ScanPhase::scanning)
    {
        if (mDwellReset)
        {
            mDwellReset = false;
            mDwellUntilUs = now_us + (1'000ULL * p.dwell_ms);
        }

        if (now_us >= mDwellUntilUs)
        {
            if (p.members > 1U)
            {
                tune_member(static_cast<std::uint8_t>((mMember + 1U) % p.members));
            }
            else
            {
                mDwellUntilUs = now_us + (1'000ULL * p.dwell_ms); // one channel: stay on it
            }
        }

        return {};
    }

    // Tuning.
    if (!mTuneSent)
    {
        if (mTuner->tune(mTuneRequest, mRequestedHz, p.parked_tx_hz))
        {
            mTuneSent = true;
            mTuneStartUs = now_us;
        }

        return {};
    }

    const radio_tuner::Result result = mTuner->result();

    if (result.request != mTuneRequest)
    {
        if (now_us - mTuneStartUs > tune_timeout_us)
        {
            fault("the radio service did not answer a tune; the scan stopped");
            return {true, severity_fault, static_cast<std::uint16_t>(ale1::Status::station_failure), inhibit::runtime_fault, mDetail};
        }

        return {};
    }

    if (result.ok && result.hertz == mRequestedHz)
    {
        mConfirmedHz = mRequestedHz;
        ++mChannelGeneration; // a confirmed capture-channel transition
        mTuneFailures = 0;
        mScan = ScanPhase::scanning;
        mDwellUntilUs = now_us + (1'000ULL * p.dwell_ms);
        if (const rx_shared::Region* const shared = rx_shared::region(); shared != nullptr)
        {
            mWordsSeen = shared->words_accepted; // only what this channel brings holds it
        }

        if (mHoldQueued)
        {
            mHoldQueued = false;
            mHoldOutcome = {true, true, {}};
            mScan = ScanPhase::manual_hold;
            set_detail("holding the channel");
            return {};
        }

        set_detail("scanning");
        return {};
    }

    if (++mTuneFailures >= tune_attempts)
    {
        fault("the radio did not confirm the channel; the scan stopped");
        return {true, severity_fault, static_cast<std::uint16_t>(ale1::Status::station_failure), inhibit::radio_not_ready, mDetail};
    }

    tune_member(mMember); // once more
    return {};
}

// The signal hold (ScanPhase 4): an ALE word accepted on the confirmed channel
// pauses the dwell; each further word holds it one more frame gap (five words,
// Tlww); only a frame gap with no word resumes the dwell where it paused.
// A reception does not end the hold. A sounding repeats its conclusion for the
// sender's whole scan period, so its first copy is published while the next is
// already on the air: resuming then retuned partway through that copy, and the
// decoder closed what it had heard (TIS N5P of N5PWU) as a one-word sounding,
// credited to the next channel.
// The evidence is A7-0's decoder: an accepted word, not an energy guess.
void Station::watch_signal(const std::uint64_t now_us) noexcept
{
    const rx_shared::Region* const shared = rx_shared::region();

    if (shared == nullptr)
    {
        return;
    }

    const std::uint32_t words = shared->words_accepted;
    const bool new_word = words != mWordsSeen;
    mWordsSeen = words;

    if (mScan == ScanPhase::scanning && new_word)
    {
        mDwellLeftUs = (mDwellUntilUs > now_us) ? (mDwellUntilUs - now_us) : 0U;
        mSignalUntilUs = now_us + signal_hold_us;
        mScan = ScanPhase::signal_hold;
        set_detail("signal heard: listening");
        return;
    }

    if (mScan != ScanPhase::signal_hold)
    {
        return;
    }

    if (new_word)
    {
        mSignalUntilUs = now_us + signal_hold_us;
    }

    if (now_us >= mSignalUntilUs)
    {
        mScan = ScanPhase::scanning;
        mDwellUntilUs = now_us + mDwellLeftUs;
        set_detail("scanning");
    }
}

// A transmission, an exchange or a link is in progress. A stopped scan can
// carry one (a call on its last channel), so each command that needs the
// station quiet asks this, not the scan's phase.
Station::Blocker Station::exchange_blocker() const noexcept
{
    if (mSound != Sound::none)
    {
        return {inhibit::busy, (mPurpose == Purpose::sounding) ? "a sounding is in progress" : "a call frame is on the air"};
    }

    if (mLink.state() != modem::m141::Ale2GLinkState::idle)
    {
        return {inhibit::busy, "a call is in progress"};
    }

    return {};
}

// The channel a call goes out on: one the station is staying on. That is a
// channel held with Scan hold, or the last confirmed channel of a stopped
// scan while receive is still on (Scan stop keeps the radio and the receive
// path there; the response has to be heard). The plan must still name it:
// the settings can change while the scan is stopped, and a channel index
// that now means another frequency, or another TX permission, is stale.
// The radio service checks once more before it keys: it reads the radio's
// frequency and refuses a key anywhere but on the channel named.
Station::Blocker Station::channel_blocker() const noexcept
{
    if (mScan != ScanPhase::manual_hold && mScan != ScanPhase::stopped)
    {
        return {inhibit::no_channel, "hold a confirmed channel, or stop the scan on one, first"};
    }

    if (!has_channel())
    {
        return {inhibit::no_channel, "no confirmed channel: start the scan and hold or stop on a channel"};
    }

    if (mScan == ScanPhase::stopped && !mReceive)
    {
        return {inhibit::no_channel, "receive is off: enable receive on the confirmed channel first"};
    }

    const settings::Summary& p = plan();
    const bool current = mActive->present() && mMember < p.members && p.member_channel[mMember] == mChannel && mChannel < settings::max_channels && p.channel_hz[mChannel] == mConfirmedHz;

    if (!current)
    {
        return {inhibit::no_channel, "the channel plan changed: start the scan to confirm a channel"};
    }

    return {};
}

Station::Blocker Station::sound_blocker() const noexcept
{
    if (const Blocker busy = exchange_blocker(); busy.inhibit != inhibit::none)
    {
        return busy;
    }

    if (mScan != ScanPhase::manual_hold || !has_channel())
    {
        return {inhibit::no_channel, "hold a confirmed channel first (Scan hold)"};
    }

    if (!mActive->present() || !plan().channel_allows_tx(mChannel) || !plan().group_sounding)
    {
        return {inhibit::no_channel, "the channel or its group does not allow sounding"};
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

void Station::sound(const bool invite, const std::uint64_t now_us) noexcept
{
    const settings::Summary& p = plan();
    mRender->request_sounding(invite, p.own_address(), p.sounding_s);
    mPurpose = Purpose::sounding;
    mSound = Sound::rendering;
    mSoundSent = false;
    mSoundStartUs = now_us;
    mSoundAbort = {};
    mSoundOutcome = {};
    set_detail(invite ? "rendering a TIS sounding" : "rendering a TWAS sounding");
}

void Station::abort_sound(const std::string_view why) noexcept
{
    if (mSound == Sound::none || !mSoundAbort.empty())
    {
        return;
    }

    mSoundAbort = why;

    if (mSound == Sound::transmitting && mSoundSent)
    {
        mTuner->abort_transmit(); // its result arrives after the unkey
    }
}

Station::SoundOutcome Station::take_hold_outcome() noexcept
{
    // Any way out of the tune but its confirmation (a fault, a stop, StopAle)
    // fails the queued hold, with the station's own reason.
    if (mHoldQueued && mScan != ScanPhase::tuning)
    {
        mHoldQueued = false;
        mHoldOutcome = {true, false, mDetail.empty() ? std::string_view{"the channel was not confirmed"} : mDetail};
    }

    const SoundOutcome outcome = mHoldOutcome;
    mHoldOutcome = {};
    return outcome;
}

Station::SoundOutcome Station::take_sound_outcome() noexcept
{
    const SoundOutcome outcome = mSoundOutcome;
    mSoundOutcome = {};
    return outcome;
}

Station::Notice Station::service_sound(const std::uint64_t now_us) noexcept
{
    if (mSound == Sound::rendering)
    {
        if (!mSoundAbort.empty())
        {
            return finish_sound(false, mSoundAbort, now_us); // nothing keyed yet
        }

        const RenderClient::Reply reply = mRender->reply();

        if (!reply.done)
        {
            return (now_us - mSoundStartUs > render_timeout_us) ? finish_sound(false, "the modem core did not render the transmission", now_us) : Notice{};
        }

        if (!reply.ok)
        {
            return finish_sound(false, reply.error.empty() ? std::string_view{"the modem core could not render the transmission"} : reply.error, now_us);
        }

        mSoundSamples = reply.samples;
        mSoundCount = reply.count;
        mSoundRequest = next_request();
        mSound = Sound::transmitting;
        set_detail((mPurpose == Purpose::sounding) ? "sounding" : "call frame on the air");
    }

    if (!mSoundSent)
    {
        if (!mSoundAbort.empty())
        {
            return finish_sound(false, mSoundAbort, now_us); // not handed over: nothing keyed
        }

        if (!mTuner->transmit(mSoundRequest, mConfirmedHz, mSoundSamples, mSoundCount))
        {
            return {}; // the radio service's queue is full: again next time
        }

        mSoundSent = true;
        mSoundStartUs = now_us;
        mSoundDeadlineUs = now_us + (1'000ULL * (mSoundCount / 48U)) + transmit_margin_us;
        return {};
    }

    const radio_tuner::Result result = mTuner->result();

    if (result.request == mSoundRequest)
    {
        if (!mSoundAbort.empty())
        {
            return finish_sound(false, mSoundAbort, now_us);
        }

        return result.ok ? finish_sound(true, {}, now_us) : finish_sound(false, "the radio did not complete the transmission", now_us);
    }

    if (now_us > mSoundDeadlineUs && mSoundAbort.empty())
    {
        // An abort is a request, not proof that the radio has unkeyed. Keep
        // the render buffer and station busy until the radio publishes its
        // checked completion (or its required task faults and resets).
        abort_sound("the radio service did not finish the transmission");
        set_detail("the radio service did not finish the transmission; waiting for receive recovery");
        return {true, severity_warning, static_cast<std::uint16_t>(ale1::Status::station_failure), inhibit::none, mDetail};
    }

    return {};
}

Station::Notice Station::finish_sound(const bool ok, const std::string_view why, const std::uint64_t now_us) noexcept
{
    mSound = Sound::none;
    mSoundSent = false;
    mSoundAbort = {};

    if (mPurpose == Purpose::link)
    {
        leg_done(ok, why, now_us);
        return ok ? Notice{} : Notice{true, severity_warning, static_cast<std::uint16_t>(ale1::Status::station_failure), inhibit::none, why};
    }

    mSoundOutcome = {true, ok, why};
    set_detail(ok ? "sounding sent; holding the channel" : why);

    if (ok)
    {
        return {};
    }

    return {true, severity_warning, static_cast<std::uint16_t>(ale1::Status::station_failure), inhibit::none, why};
}

void Station::tune_member(const std::uint8_t member) noexcept
{
    const settings::Summary& p = plan();
    mMember = member;
    mChannel = p.member_channel[member];
    mRequestedHz = p.channel_hz[mChannel];
    mConfirmedHz = 0;
    mTuneRequest = next_request();
    mTuneSent = false;
    mScan = ScanPhase::tuning;
    set_detail("tuning");
}

std::uint32_t Station::next_request() noexcept
{
    mTuneRequest = (mTuneRequest == 0xFFFF'FFFFU) ? 1U : mTuneRequest + 1U;
    return mTuneRequest;
}

void Station::owe_end_scan() noexcept
{
    mEndScanOwed = true;
}

void Station::fault(const std::string_view why) noexcept
{
    owe_end_scan();
    mScan = ScanPhase::faulted;
    mConfirmedHz = 0;

    if (mHold == Hold::none)
    {
        mHold = Hold::runtime_fault;
    }

    set_detail(why);
}

void Station::set_detail(const std::string_view detail) noexcept
{
    mDetail = detail;
    ++mChanges;
}

Station::Blocker Station::receive_blocker(const bool enable) const noexcept
{
    if (!enable)
    {
        if (const Blocker busy = exchange_blocker(); busy.inhibit != inhibit::none)
        {
            return busy; // a call on a stopped scan's channel still needs receive
        }

        return scan_idle() ? Blocker{} : Blocker{inhibit::busy, "stop the scan first (or StopAle)"};
    }

    if (!mActive->present())
    {
        return {inhibit::station_unconfigured, "apply a settings record first"};
    }

    if (plan().loss_policy == 0U)
    {
        return {inhibit::policy_unconfigured, "apply a loss policy durably first"};
    }

    if (mHold == Hold::controller_stop)
    {
        return {inhibit::controller_loss, "the controller was lost: send ResumeAfterControllerLoss"};
    }

    if (!radio_attached())
    {
        return {inhibit::radio_not_ready, "this board has no radio"};
    }

    return {};
}

void Station::set_receive(const bool enable) noexcept
{
    if (mReceive != enable)
    {
        mReceive = enable;
        set_detail(enable ? "receive enabled" : "stopped");
    }
}

Station::Blocker Station::scan_blocker(const std::uint8_t action) const noexcept
{
    switch (action)
    {
    case 0: // start
        // A call on a stopped scan's channel holds that channel: a new scan
        // would take the radio from under it. Scan stop or StopAle ends it.
        if (const Blocker busy = exchange_blocker(); busy.inhibit != inhibit::none)
        {
            return busy;
        }

        if (!scan_idle())
        {
            return {inhibit::busy, "stop the current scan first"};
        }

        if (const Blocker receive = receive_blocker(true); receive.inhibit != inhibit::none)
        {
            return receive;
        }

        if (!plan().has_group)
        {
            return {inhibit::no_channel, "select a group in the settings"};
        }

        if (plan().members == 0U)
        {
            return {inhibit::no_channel, "add a channel to the selected group"};
        }

        if (!radio_ready())
        {
            return {inhibit::radio_not_ready, "the radio has not confirmed receive"};
        }

        return {};

    case 1: // hold
        if (const Blocker busy = exchange_blocker(); busy.inhibit != inhibit::none)
        {
            return busy;
        }

        if (mScan == ScanPhase::tuning)
        {
            // Queued for the channel being tuned (a slow radio tunes for a third of
            // each step; refusing then bounced the operator's press).
            return mHoldQueued ? Blocker{inhibit::busy, "a hold is waiting for its channel"} : Blocker{};
        }

        return (mScan == ScanPhase::scanning || mScan == ScanPhase::signal_hold) ? Blocker{} : Blocker{inhibit::busy, "wait for a confirmed channel"};

    case 2: // resume
        if (const Blocker busy = exchange_blocker(); busy.inhibit != inhibit::none)
        {
            return busy;
        }

        return (mScan == ScanPhase::manual_hold || mHoldQueued) ? Blocker{} : Blocker{inhibit::busy, "no channel is held"};

    default: // stop: always, a no-op when stopped
        return {};
    }
}

void Station::scan(const std::uint8_t action, const std::uint64_t /*now_us*/) noexcept
{
    switch (action)
    {
    case 0:
        if (mHold == Hold::runtime_fault)
        {
            mHold = Hold::none;
        }

        mReceive = true;
        mTuneFailures = 0;
        mEndScanOwed = false; // this scan's first tune prepares the radio again
        tune_member(0);
        break;

    case 1:
        if (mScan == ScanPhase::tuning)
        {
            mHoldQueued = true;
            set_detail("holding the channel once it is confirmed");
            break;
        }

        mScan = ScanPhase::manual_hold;
        set_detail("holding the channel");
        break;

    case 2:
        if (mHoldQueued)
        {
            // Resumed before the channel was confirmed: the tune goes on, unheld.
            mHoldQueued = false;
            mHoldOutcome = {true, false, "resumed before the channel was confirmed"};
            set_detail("tuning");
            break;
        }

        mScan = ScanPhase::scanning;
        mDwellReset = true; // a full dwell here, then on
        set_detail("scanning");
        break;

    default:
    {
        // Scan stop also ends a call made on a stopped scan's channel: the
        // scan's phase does not change then, but the detail must say so.
        const bool exchange = exchange_blocker().inhibit != inhibit::none;
        end_link(2U, "the scan was stopped");
        abort_sound("the scan was stopped");

        if (mScan == ScanPhase::stopped && exchange)
        {
            set_detail("call stopped; receiving on the last channel");
        }

        if (mScan != ScanPhase::stopped)
        {
            owe_end_scan();
            mScan = ScanPhase::stopped;

            if (mHold == Hold::runtime_fault)
            {
                mHold = Hold::none;
            }

            set_detail("scan stopped; receiving on the last channel");
        }
        break;
    }
    }
}

void Station::stop() noexcept
{
    end_link(2U, "StopAle");
    abort_sound("StopAle");
    const bool changed = mScan != ScanPhase::stopped || mReceive || mHold == Hold::runtime_fault;

    if (mScan != ScanPhase::stopped)
    {
        owe_end_scan();
    }

    mScan = ScanPhase::stopped;
    mReceive = false;

    if (mHold == Hold::runtime_fault)
    {
        mHold = Hold::none;
    }

    if (changed)
    {
        set_detail("stopped");
    }
}

bool Station::resume_after_loss(const std::uint64_t now_us) noexcept
{
    if (mHold == Hold::controller_receive_only)
    {
        mHold = Hold::none;
        set_detail(scan_idle() ? "controller loss hold cleared" : mDetail);
        return true;
    }

    if (mHold != Hold::controller_stop)
    {
        return false;
    }

    mHold = Hold::none;
    mReceive = mLostReceive;
    set_detail(mReceive ? "receive resumed" : "controller loss hold cleared");

    if (mLostScan)
    {
        if (scan_blocker(0).inhibit == inhibit::none)
        {
            scan(0, now_us);
        }
        else
        {
            set_detail("receive resumed; the scan could not restart");
        }
    }

    mLostReceive = false;
    mLostScan = false;
    return true;
}

Station::Notice Station::controller_lost(const std::uint64_t /*now_us*/) noexcept
{
    const std::uint8_t policy = mActive->present() ? plan().loss_policy : 0U;
    constexpr auto lost = static_cast<std::uint16_t>(ale1::Status::controller_lost);
    // Ending the link clears its resume intent. Policy 2 keeps the receive
    // scan, including one held only while answering a call. Preserve that
    // intent until the cancelled leg has released the radio.
    const bool resume_scan = mResumeScanAfterLink;

    if (policy != 1U)
    {
        end_link(3U, "the controller was lost"); // policies 2 and 3 hold TX
        abort_sound("the controller was lost");
    }

    switch (policy)
    {
    case 1:
        return {true, severity_warning, lost, inhibit::none, "controller lost; the station carries on (loss policy 1)"};

    case 2:
        if (mHold != Hold::controller_stop)
        {
            mHold = Hold::controller_receive_only;
            mResumeScanAfterLink = resume_scan;
        }

        set_detail("controller lost; receive and scan carry on, TX held (loss policy 2)");
        return {true, severity_warning, lost, inhibit::controller_loss, mDetail};

    case 3:
        if (mHold != Hold::controller_stop)
        {
            mLostReceive = mReceive;
            mLostScan = !scan_idle(); // running or held; a faulted or stopped scan is not restarted
        }

        if (mScan != ScanPhase::stopped)
        {
            owe_end_scan();
        }

        mScan = ScanPhase::stopped;
        mReceive = false;
        mHold = Hold::controller_stop;
        set_detail("controller lost; receive and scan stopped (loss policy 3)");
        return {true, severity_warning, lost, inhibit::controller_loss, mDetail};

    default:
        return {true, severity_warning, lost, inhibit::policy_unconfigured, "controller lost; the station is unconfigured"};
    }
}

} // namespace ale_station
