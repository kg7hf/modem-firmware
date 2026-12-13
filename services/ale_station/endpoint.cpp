/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The ALE1 v1.0 station endpoint (endpoint.hpp).

#include "endpoint.hpp"
#include "endpoint_result.hpp"

#include <atomic>

#include "link/rx_shared.hpp"

#include <algorithm>

namespace ale_station
{

using ale1::Phase;
using ale1::Status;

namespace
{

constexpr std::uint64_t ms = 1'000;
constexpr std::uint64_t lease_us = 3'000 * ms;
constexpr std::uint64_t ready_period_us = 250 * ms;
constexpr std::uint64_t incomplete_frame_us = 5'000 * ms;
constexpr std::uint64_t anchor_life_us = 10'000 * ms;
constexpr std::uint32_t utc_validity_max_ms = 3'600'000;
constexpr std::size_t max_frames_per_service = 4;
constexpr std::size_t max_bytes_per_service = 4'096;

// The station instance (section 4): established once per boot.
constexpr std::uint64_t station_epoch = 1;

// Inhibit reasons (section 4) beside the station's (station.hpp).
constexpr std::uint16_t inhibit_none = inhibit::none;
constexpr std::uint16_t inhibit_permission_off = inhibit::permission_off;
constexpr std::uint16_t inhibit_output_not_ready = inhibit::output_not_ready;
constexpr std::uint16_t inhibit_save_failed_disable = inhibit::save_failed_disable;
constexpr std::uint16_t inhibit_controller_loss = inhibit::controller_loss;
constexpr std::uint16_t inhibit_policy_unconfigured = inhibit::policy_unconfigured;
constexpr std::uint16_t inhibit_runtime_fault = inhibit::runtime_fault;
constexpr std::uint16_t inhibit_busy = inhibit::busy;
constexpr std::uint16_t inhibit_station_unconfigured = inhibit::station_unconfigured;

constexpr std::uint8_t readiness_unavailable = 0;
constexpr std::uint8_t readiness_not_ready = 1;
constexpr std::uint8_t readiness_ready = 2;
constexpr std::uint8_t hold_policy_unconfigured = 1;
constexpr std::uint8_t utc_source_pc_estimate = 3;

// Time bases (section 9).
constexpr std::uint8_t basis_occurrence = 0;
constexpr std::uint8_t basis_capture = 1;
constexpr std::uint8_t basis_publication = 2;

// A reception's capture time comes from how far its end lies behind the
// newest sample the M4 has written into the receive ring.  The radio service
// writes every 5 ms, but a scan step can hold it for up to its USB receive
// ring's depth (341 ms), so the newest sample is up to that much older than
// "now" and the reception ended up to that much earlier than the estimate.
constexpr std::uint32_t capture_uncertainty_us = 350'000;
constexpr std::uint32_t capture_rate_hz = 48'000;
// A reception further behind than this is taken to be misplaced (the
// decoder posts a reception within seconds of its end).
constexpr std::uint32_t capture_behind_max = 60U * capture_rate_hz;

// Event kinds (section 9).
constexpr std::uint16_t event_reception = 1;
constexpr std::uint16_t event_link_transition = 3;
constexpr std::uint16_t event_peer_lqa = 5;
constexpr std::uint16_t event_config_change = 6;
constexpr std::uint16_t event_health = 7;

// PersistencePhase (section 4).
constexpr std::uint8_t persistence_clean = 0;
constexpr std::uint8_t persistence_saving = 1;
constexpr std::uint8_t persistence_saved_not_active = 2;
constexpr std::uint8_t persistence_failed = 3;

struct Capability
{
    std::uint16_t operation;
    std::uint16_t variants;
};

// Every mandatory operation (section 5), with all its variants, and the TX
// operations implemented: Sound, Call (bit 0 ordinary, bit 1 directed LQA)
// and Unlink.
#if CONTROL_RECEPTIONS
inline constexpr std::size_t call_capabilities = 2; // Call, Unlink: a board that hears frames
inline constexpr std::size_t call_actions = 3;
#else
inline constexpr std::size_t call_capabilities = 0;
inline constexpr std::size_t call_actions = 0;
#endif

constexpr std::array<Capability, 18 + call_capabilities> capabilities{{
    {ale1::op::hello, 0x1},
    {ale1::op::heartbeat, 0x1},
    {ale1::op::get_snapshot, 0x1},
    {ale1::op::get_request_result, 0x1},
    {ale1::op::detach, 0x1},
    {ale1::op::get_time, 0x1},
    {ale1::op::set_utc, 0x1},
    {ale1::op::read_settings, 0x3},
    {ale1::op::validate_settings, 0x1},
    {ale1::op::apply_settings, 0x3},
    {ale1::op::save_settings, 0x1},
    {ale1::op::set_receive_enabled, 0x3},
    {ale1::op::scan, 0xF},
    {ale1::op::set_transmit_enabled, 0x3},
    {ale1::op::sound, 0x3}, // 0 TWAS, 1 TIS
#if CONTROL_RECEPTIONS
    {ale1::op::call, 0x3},  // 0 ordinary, 1 directed LQA
    {ale1::op::unlink, 0x1},
#endif
    {ale1::op::stop_ale, 0x1},
    {ale1::op::resume_after_controller_loss, 0x1},
    {ale1::op::read_events, 0x1},
}};

struct Action
{
    std::uint16_t operation;
    std::uint8_t variant;
};

// Every supported variant of the state-changing station operations, in
// ascending (operation, variant) order (section 8).
constexpr std::array<Action, 15 + call_actions> actions{{
    {ale1::op::apply_settings, 0},
    {ale1::op::apply_settings, 1},
    {ale1::op::save_settings, 0},
    {ale1::op::set_receive_enabled, 0},
    {ale1::op::set_receive_enabled, 1},
    {ale1::op::scan, 0},
    {ale1::op::scan, 1},
    {ale1::op::scan, 2},
    {ale1::op::scan, 3},
    {ale1::op::set_transmit_enabled, 0},
    {ale1::op::set_transmit_enabled, 1},
    {ale1::op::sound, 0},
    {ale1::op::sound, 1},
#if CONTROL_RECEPTIONS
    {ale1::op::call, 0},
    {ale1::op::call, 1},
    {ale1::op::unlink, 0},
#endif
    {ale1::op::stop_ale, 0},
    {ale1::op::resume_after_controller_loss, 0},
}};

// At most max bytes of text (string_view::substr keeps a throw path).
std::string_view prefix(const std::string_view text, const std::size_t max) noexcept
{
    return {text.data(), std::min(text.size(), max)};
}

bool all_zero(const std::span<const std::uint8_t> bytes) noexcept
{
    return std::all_of(bytes.begin(), bytes.end(), [](const std::uint8_t b) { return b == 0U; });
}

} // namespace


Endpoint::Endpoint(const std::span<std::uint8_t> rx, const std::span<std::uint8_t> tx, const Identity& identity, const Storage& storage, const radio_tuner::Tuner* const tuner,
                   RenderClient* const render) noexcept
    : mRx{rx}, mTx{tx}, mIdentity{identity}, mStorage{storage}, mStation{storage.active, tuner, render}
{
}

void Endpoint::load_saved() noexcept
{
    settings::Record& saved = *mStorage.saved;

    if (!mStorage.store->available())
    {
        mIdentity.log("control: no settings storage on this board; settings are volatile\r\n");
        return;
    }

    if (!mStorage.store->load(saved))
    {
        mIdentity.log("control: no saved settings record\r\n");
        return;
    }

    settings::Errors errors;
    settings::Summary summary;

    if (settings::validate(saved.encoded(), errors, summary) != settings::Check::valid)
    {
        mIdentity.log("control: the saved settings record (revision %u) is not valid; ignored\r\n", static_cast<unsigned>(saved.revision));
        saved.clear();
        return;
    }

    // Cold boot: the saved record becomes active; the station stays stopped.
    // A record saved by firmware from before the link timeout is schema 1;
    // it is held at schema 2 with the default, and the card keeps its copy
    // until the next save.
    saved.summary = summary;
    settings::to_current_schema(saved);
    *mStorage.active = saved;
    mNextRevision = saved.revision + 1U;
    publish_config();
    mIdentity.log("control: settings revision %u loaded: %u channels, %u groups, loss policy %u\r\n", static_cast<unsigned>(saved.revision), summary.channels, summary.groups,
                  summary.loss_policy);
}

// Transport ----------------------------------------------------------------

void Endpoint::service(const pc_link::Link& link, const std::uint64_t now_us) noexcept
{
    mNowUs = now_us;

    if (!mRadioStarted)
    {
        start_radio();
    }

    if (const std::uint32_t generation = link.generation(); generation != mGeneration)
    {
        transport_reset(generation, now_us);
    }

    if (mSession != 0U && now_us > mLeaseUntilUs)
    {
        revoke("heartbeat lease expired");
    }

    expire_utc(now_us);
    progress_write();
    mStation.set_answer(answer_permitted());
    // The policy part alone: the station waits for the transmit path itself.
    mStation.set_tx_permitted(tx_policy_inhibit() == inhibit_none);
    publish_notice(mStation.service(now_us));
    finish_sound();
    finish_hold();
    ingest_receptions();
    finish_link();
    publish_link();

    if (mStation.changes() != mStationChanges)
    {
        mStationChanges = mStation.changes();
        ++mSnapshotRevision;
    }

    flush(link);

    if (!link.connected())
    {
        return;
    }

    if (mSendReady && mTxUsed == 0U && now_us >= mNextReadyUs)
    {
        queue_ready();
        mNextReadyUs = now_us + ready_period_us;
        flush(link);
    }

    receive(link, now_us);
}

void Endpoint::transport_reset(const std::uint32_t generation, const std::uint64_t now_us) noexcept
{
    if (mSession != 0U)
    {
        revoke("transport reset");
    }

    mGeneration = generation;
    ++mTransportEpoch;
    mRxUsed = 0;
    mTxUsed = 0;
    mTxSent = 0;
    mDiscarding = false;
    mSendReady = true;
    mNextReadyUs = now_us;
}

void Endpoint::framing_failure(const char* const why) noexcept
{
    mIdentity.log("pc link: framing failure (%s); ignoring the stream until the PC resets it\r\n", why);
    revoke("framing failure");
    mRxUsed = 0;
    mSendReady = false;
    mDiscarding = true;
}

void Endpoint::revoke(const char* const why) noexcept
{
    if (mSession == 0U)
    {
        return;
    }

    // The session is invalid before the loss policy runs, so nothing
    // buffered can reverse it.  A settings write in progress finishes
    // (section 7).
    mIdentity.log("pc link: session %u ended (%s)\r\n", static_cast<unsigned>(mSession), why);
    mSession = 0;
    mAnchors = {};

    const Station::Notice notice = mStation.controller_lost(mNowUs);
    mIdentity.log("control: %s\r\n", notice.diagnostic.data()); // string literals: terminated
    publish_notice(notice);
}

void Endpoint::flush(const pc_link::Link& link) noexcept
{
    while (mTxSent < mTxUsed)
    {
        const std::size_t sent = link.write(mGeneration, std::span<const std::uint8_t>{mTx}.subspan(mTxSent, mTxUsed - mTxSent));

        if (sent == 0U)
        {
            return;
        }

        mTxSent += sent;
    }

    mTxUsed = 0;
    mTxSent = 0;
}

void Endpoint::queue_ready() noexcept
{
    const ale1::Header header{ale1::Kind::transport_ready, 0, 8, 0, 0, mIdentity.boot};
    ale1::encode_header(header, mTx.first<ale1::header_bytes>());
    ale1::Writer payload{mTx.subspan(ale1::header_bytes, 8)};
    payload.u64(mTransportEpoch);
    mTxUsed = ale1::header_bytes + 8U;
}

void Endpoint::receive(const pc_link::Link& link, const std::uint64_t now_us) noexcept
{
    std::size_t frames = 0;
    std::size_t bytes = 0;

    while (frames < max_frames_per_service && bytes < max_bytes_per_service && mTxUsed == 0U)
    {
        if (mDiscarding)
        {
            std::array<std::uint8_t, 64> sink{};
            const std::size_t dropped = link.read(sink);
            bytes += dropped;

            if (dropped == 0U)
            {
                return;
            }

            continue;
        }

        const std::size_t wanted = (mRxUsed < ale1::header_bytes) ? ale1::header_bytes - mRxUsed : ale1::header_bytes + mRxHeader.payload_bytes - mRxUsed;
        const std::size_t room = std::min(wanted, max_bytes_per_service - bytes);
        const std::size_t got = (room != 0U) ? link.read(mRx.subspan(mRxUsed, room)) : 0U;

        if (got == 0U)
        {
            if (mRxUsed != 0U && now_us - mFrameStartUs > incomplete_frame_us)
            {
                framing_failure("frame incomplete for 5 s");
            }

            return;
        }

        if (mRxUsed == 0U)
        {
            mFrameStartUs = now_us;
        }

        mRxUsed += got;
        bytes += got;

        if (mRxUsed == ale1::header_bytes)
        {
            switch (ale1::decode_header(std::span<const std::uint8_t>{mRx}.first<ale1::header_bytes>(), mRxHeader))
            {
            case ale1::HeaderCheck::ok:
                break;
            case ale1::HeaderCheck::bad_magic:
                framing_failure("bad magic");
                return;
            case ale1::HeaderCheck::bad_version:
                framing_failure("unsupported version");
                return;
            case ale1::HeaderCheck::bad_reserved:
                framing_failure("reserved bits set");
                return;
            case ale1::HeaderCheck::too_long:
                framing_failure("payload too long");
                return;
            }

            if (mRxHeader.kind != ale1::Kind::request)
            {
                framing_failure("not a request");
                return;
            }
        }

        if (mRxUsed >= ale1::header_bytes && mRxUsed == ale1::header_bytes + mRxHeader.payload_bytes)
        {
            const Request request{mRxHeader, std::span<const std::uint8_t>{mRx}.subspan(ale1::header_bytes, mRxHeader.payload_bytes)};
            mRxUsed = 0;
            ++frames;
            dispatch(request, now_us);
            flush(link);
        }
    }
}

// Requests -----------------------------------------------------------------

void Endpoint::dispatch(const Request& request, const std::uint64_t now_us) noexcept
{
    const ale1::Header& header = request.header;

    if (header.operation == ale1::op::hello)
    {
        answer_hello(request, now_us);
        return;
    }

    if (mSession == 0U || header.session != mSession || header.boot != mIdentity.boot)
    {
        // No authority: a request before Hello, from an old session, or for
        // another boot.  No effects.
        Result result{*this, request, header.session};
        outcome(result.out(), Phase::rejected, Status::stale, "no session: send Hello after TransportReady");
        result.finish();
        return;
    }

    if (header.id == 0U)
    {
        reply(request, Phase::rejected, Status::invalid, "request ID must be nonzero");
        return;
    }

    if (header.id <= mHighWater)
    {
        answer_duplicate(request);
        return;
    }

    mHighWater = header.id;
    answer_session_request(request, now_us);
}

void Endpoint::answer_hello(const Request& request, const std::uint64_t now_us) noexcept
{
    const ale1::Header& header = request.header;

    // The same Hello again on this connection gets its original success.
    if (mSession != 0U)
    {
        const bool same = header.id == mHelloId && request.payload.size() == mHelloBytes && std::equal(request.payload.begin(), request.payload.end(), mHello.begin());

        if (same)
        {
            Result result{*this, request, mSession};
            outcome(result.out(), Phase::completed, Status::ok, {});
            hello_info(result.out());
            result.finish();
        }
        else
        {
            reply(request, Phase::rejected, Status::busy, "another controller holds this station");
        }

        return;
    }

    ale1::Reader in{request.payload};
    const std::uint64_t epoch = in.u64();
    const std::uint8_t min_major = in.u8();
    const std::uint8_t min_minor = in.u8();
    const std::uint8_t max_major = in.u8();
    const std::uint8_t max_minor = in.u8();
    const auto client_id = in.bytes(32);
    const auto client_name = in.text(63);

    Result result{*this, request, 0};

    if (!in.finished() || client_id.empty() || header.id == 0U || header.session != 0U || (header.boot != 0U && header.boot != mIdentity.boot))
    {
        const bool stale = in.finished() && header.boot != 0U && header.boot != mIdentity.boot;
        outcome(result.out(), Phase::rejected, stale ? Status::stale : Status::invalid, stale ? "Hello for another boot" : "malformed Hello");
        result.finish();
        return;
    }

    if (!mSendReady || epoch != mTransportEpoch)
    {
        outcome(result.out(), Phase::rejected, Status::stale, "Hello does not carry the current TransportReady epoch");
        result.finish();
        return;
    }

    // The highest of 1.0, 1.1 and 1.2 the client's range reaches. A client
    // from before 1.2 asks for less and gets the session it always had.
    const std::optional<std::uint8_t> selected = ale1::select_minor(min_major, min_minor, max_major, max_minor);

    if (!selected)
    {
        outcome(result.out(), Phase::rejected, Status::incompatible, "this station speaks ALE1 1.0 to 1.2");
        result.finish();
        return;
    }

    mMinor = *selected;

    mSession = ++mLastSession;
    mLeaseUntilUs = now_us + lease_us;
    mHighWater = header.id;
    mHelloId = header.id;
    mHelloBytes = static_cast<std::uint8_t>(request.payload.size());
    std::copy(request.payload.begin(), request.payload.end(), mHello.begin());
    mSendReady = false;
    mAnchors = {};

    Result success{*this, request, mSession};
    outcome(success.out(), Phase::completed, Status::ok, {});
    hello_info(success.out());
    success.finish();

    // The console's printf has no %.*s: copy the name out, terminated.
    std::array<char, 64> name{};
    std::copy_n(client_name.begin(), std::min(client_name.size(), name.size() - 1U), name.begin());
    mIdentity.log("pc link: session %u for \"%s\"\r\n", static_cast<unsigned>(mSession), name.data());
}

// A request ID at or below the high-water mark is never executed again.
// No outcomes are kept, so the answer is always unknown.
void Endpoint::answer_duplicate(const Request& request) noexcept
{
    reply(request, Phase::unknown, Status::unknown_outcome, "request ID already used");
}

void Endpoint::answer_session_request(const Request& request, const std::uint64_t now_us) noexcept
{
    const std::span<const std::uint8_t> payload = request.payload;

    switch (request.header.operation)
    {
    case ale1::op::heartbeat:
        if (!payload.empty())
        {
            reply(request, Phase::rejected, Status::invalid, "Heartbeat has no payload");
            return;
        }

        mLeaseUntilUs = now_us + lease_us;
        reply(request, Phase::completed, Status::ok, {});
        return;

    case ale1::op::get_snapshot:
        answer_get_snapshot(request);
        return;

    case ale1::op::get_request_result:
        answer_get_request_result(request);
        return;

    case ale1::op::detach:
        if (!payload.empty())
        {
            reply(request, Phase::rejected, Status::invalid, "Detach has no payload");
            return;
        }

        reply(request, Phase::completed, Status::ok, {});
        revoke("detached");
        return;

    case ale1::op::get_time:
        answer_get_time(request, now_us);
        return;

    case ale1::op::set_utc:
        answer_set_utc(request, now_us);
        return;

    case ale1::op::read_settings:
        answer_read_settings(request);
        return;

    case ale1::op::validate_settings:
        answer_validate_settings(request);
        return;

    case ale1::op::apply_settings:
        answer_apply_settings(request);
        return;

    case ale1::op::save_settings:
        answer_save_settings(request);
        return;

    case ale1::op::read_events:
        answer_read_events(request);
        return;

    case ale1::op::stop_ale:
        answer_stop_ale(request);
        return;

    case ale1::op::set_receive_enabled:
        answer_set_receive_enabled(request);
        return;

    case ale1::op::scan:
        answer_scan(request, now_us);
        return;

    case ale1::op::resume_after_controller_loss:
        answer_resume_after_loss(request, now_us);
        return;

    case ale1::op::set_transmit_enabled:
        answer_set_transmit_enabled(request);
        return;

    case ale1::op::sound:
        answer_sound(request, now_us);
        return;

#if CONTROL_RECEPTIONS
    case ale1::op::call:
        answer_call(request, now_us);
        return;

    case ale1::op::unlink:
        answer_unlink(request, now_us);
        return;
#endif

    case ale1::op::read_radio:
        if (radio_offered())
        {
            answer_read_radio(request);
            return;
        }
        break;

    case ale1::op::apply_radio:
        if (radio_offered())
        {
            answer_apply_radio(request);
            return;
        }
        break;

    default:
        break;
    }

    answer_station_command(request); // not supported, or not in this session's version
}

void Endpoint::answer_get_snapshot(const Request& request) noexcept
{
    ale1::Reader in{request.payload};
    const std::uint64_t after = in.u64();

    if (!in.finished())
    {
        reply(request, Phase::rejected, Status::invalid, "GetSnapshot takes after_revision:u64");
        return;
    }

    if (after != 0U && after != mSnapshotRevision)
    {
        reply(request, Phase::rejected, Status::stale, "unknown snapshot revision");
        return;
    }

    Result result{*this, request, mSession};
    outcome(result.out(), Phase::completed, Status::ok, {});

    if (after == mSnapshotRevision)
    {
        result.out().absent(); // unchanged
    }
    else
    {
        result.out().boolean(true);
        snapshot(result.out());
    }

    result.finish();
}

void Endpoint::answer_get_request_result(const Request& request) noexcept
{
    ale1::Reader in{request.payload};
    const std::uint64_t boot = in.u64();
    const std::uint64_t session = in.u64();
    const std::uint64_t target = in.u64();

    if (!in.finished() || boot == 0U || session == 0U || target == 0U)
    {
        reply(request, Phase::rejected, Status::invalid, "GetRequestResult takes three nonzero IDs");
        return;
    }

    Result result{*this, request, mSession};
    ale1::Writer& out = result.out();
    outcome(out, Phase::completed, Status::ok, {});
    out.u64(boot);
    out.u64(session);
    out.u64(target);

    out.absent(); // unknown: no outcomes are kept
    result.finish();
}

void Endpoint::answer_get_time(const Request& request, const std::uint64_t now_us) noexcept
{
    if (!request.payload.empty())
    {
        reply(request, Phase::rejected, Status::invalid, "GetTime has no payload");
        return;
    }

    // Keep the four most recent anchors for SetUtc; the oldest goes first.
    std::rotate(mAnchors.begin(), mAnchors.begin() + 1, mAnchors.end());
    mAnchors.back() = {request.header.id, now_us};

    Result result{*this, request, mSession};
    outcome(result.out(), Phase::completed, Status::ok, {});
    result.out().u64(now_us);
    clock_status(result.out());
    result.finish();
}

void Endpoint::answer_set_utc(const Request& request, const std::uint64_t now_us) noexcept
{
    ale1::Reader in{request.payload};
    const std::uint64_t expected = in.u64();
    const std::uint64_t reference = in.u64();
    const std::int64_t unix_ms = in.i64();
    const bool has_uncertainty = in.present();
    const std::uint32_t uncertainty_ms = has_uncertainty ? in.u32() : 0U;
    const std::uint32_t valid_for_ms = in.u32();

    const auto refuse = [&](const Status status, const std::string_view why)
    {
        reply(request, Phase::rejected, status, why);
    };

    if (!in.finished())
    {
        refuse(Status::invalid, "malformed SetUtc");
        return;
    }

    if (expected != mUtcRevision)
    {
        refuse(Status::stale, "UTC revision has changed");
        return;
    }

    if (valid_for_ms == 0U)
    {
        if (reference != 0U || unix_ms != 0 || has_uncertainty)
        {
            refuse(Status::invalid, "an invalidation carries no reference, time or uncertainty");
            return;
        }

        close_mapping(now_us);
    }
    else
    {
        const auto anchor = std::find_if(mAnchors.begin(), mAnchors.end(), [reference](const Anchor& a) { return a.request == reference; });

        if (valid_for_ms > utc_validity_max_ms)
        {
            refuse(Status::invalid, "validity beyond 3,600,000 ms");
            return;
        }

        if (reference == 0U || anchor == mAnchors.end() || now_us - anchor->anchor_us > anchor_life_us || anchor->anchor_us < mUtcChangedUs)
        {
            refuse(Status::stale, "no fresh GetTime anchor with that request ID");
            return;
        }

        const std::uint64_t valid_until = anchor->anchor_us + 1'000ULL * valid_for_ms;

        if (valid_until <= now_us)
        {
            refuse(Status::invalid, "mapping already expired");
            return;
        }

        close_mapping(anchor->anchor_us);
        mMapping = {true, anchor->anchor_us, unix_ms, has_uncertainty, uncertainty_ms, valid_until, mUtcRevision + 1U};
    }

    ++mUtcRevision;
    mUtcChangedUs = now_us;
    ++mSnapshotRevision;

    reply(request, Phase::accepted, Status::ok, {});

    Result result{*this, request, mSession};
    outcome(result.out(), Phase::completed, Status::ok, {});
    clock_status(result.out());
    result.finish();
}

void Endpoint::answer_read_settings(const Request& request) noexcept
{
    ale1::Reader in{request.payload};
    const std::uint8_t selector = in.u8();

    if (!in.finished() || selector > 1U)
    {
        reply(request, Phase::rejected, Status::invalid, "selector is 0 (active) or 1 (saved)");
        return;
    }

    const settings::Record& record = (selector == 0U) ? *mStorage.active : *mStorage.saved;

    if (!record.present())
    {
        reply(request, Phase::rejected, Status::unavailable, (selector == 0U) ? "no active settings record" : "no saved settings record");
        return;
    }

    // In the session's schema. A session below 1.2 reads schema 1, which has
    // no link timeout: it cannot see a timeout another session set, and a
    // whole record it applies later puts the default back.
    Result result{*this, request, mSession};
    outcome(result.out(), Phase::completed, Status::ok, {});
    result.out().u64(record.revision); // SettingsRecord
    settings::write_for_schema(result.out(), record, settings::schema_for_minor(mMinor));
    result.finish();
}

// A refusal at admission.
void Endpoint::refuse(const Request& request, const Status status, const std::string_view diagnostic, const std::span<const settings::FieldError> errors) noexcept
{
    reply(request, Phase::rejected, status, diagnostic, errors);
}

// The preconditions a command names (section 4: E, C, A); the fields it
// does not name must be zero.
bool Endpoint::check_scope(const Request& request, const ScopeIn& scope, const unsigned need) noexcept
{
    const bool unused_set = ((need & need_command) == 0U && scope.command != 0U) || ((need & need_config) == 0U && scope.config != 0U) ||
                            ((need & need_channel) == 0U && scope.channel != 0U) || ((need & need_link) == 0U && scope.link != 0U);

    if (unused_set)
    {
        settings::Errors errors;
        errors.add(settings::field::scope, Status::invalid);
        refuse(request, Status::invalid, "unused Scope fields must be zero", errors.list());
        return false;
    }

    const bool stale = scope.epoch != station_epoch || ((need & need_command) != 0U && scope.command != mCommandScope) ||
                       ((need & need_config) != 0U && scope.config != mStorage.active->revision) ||
                       ((need & need_channel) != 0U && scope.channel != mStation.channel_generation()) ||
                       ((need & need_link) != 0U && scope.link != mStation.link_epoch());

    if (stale)
    {
        refuse(request, Status::stale, "the station's scope has changed: read the Snapshot", {});
        return false;
    }

    return true;
}

bool Endpoint::check_candidate(const Request& request, const std::span<const std::uint8_t> candidate, settings::Summary& summary) noexcept
{
    settings::Errors errors;

    // A candidate is in the session's schema: schema 2 in a 1.2 session and
    // schema 1 below it. Schema 2 in an earlier session would set a timeout
    // the session never negotiated, and schema 1 in a 1.2 session would
    // reset one without naming it.
    if (const std::uint16_t schema = settings::schema_of(candidate); schema != 0U && schema != settings::schema_for_minor(mMinor))
    {
        errors.add(settings::field::schema, Status::unsupported);
        refuse(request, Status::invalid, (mMinor >= ale1::minor_link_timeout) ? "this session takes Settings schema 2" : "this session takes Settings schema 1", errors.list());
        return false;
    }

    switch (settings::validate(candidate, errors, summary))
    {
    case settings::Check::valid:
        return true;
    case settings::Check::malformed:
        refuse(request, Status::invalid, "malformed Settings", {});
        return false;
    case settings::Check::field_errors:
        refuse(request, Status::invalid, "Settings break the field rules", errors.list());
        return false;
    }

    return false;
}

void Endpoint::answer_validate_settings(const Request& request) noexcept
{
    ale1::Reader in{request.payload};
    const ScopeIn scope{in.u64(), in.u64(), in.u64(), in.u64(), in.u64()};
    const std::span<const std::uint8_t> candidate = in.rest();
    settings::Summary summary;

    if (!in.ok())
    {
        reply(request, Phase::rejected, Status::invalid, "ValidateSettings takes a Scope and a Settings");
        return;
    }

    // Control: one terminal result, no effects.
    if (check_scope(request, scope) && check_candidate(request, candidate, summary))
    {
        reply(request, Phase::completed, Status::ok, {});
    }
}

void Endpoint::answer_apply_settings(const Request& request) noexcept
{
    ale1::Reader in{request.payload};
    const ScopeIn scope{in.u64(), in.u64(), in.u64(), in.u64(), in.u64()};
    const std::uint8_t mode = in.u8(); // 0 volatile, 1 durable
    const std::span<const std::uint8_t> candidate = in.rest();
    settings::Summary summary;

    if (!in.ok() || mode > 1U)
    {
        refuse(request, Status::invalid, "ApplySettings takes a Scope, mode 0 or 1, and a Settings", {});
        return;
    }

    if (!check_scope(request, scope))
    {
        return;
    }

    if (mWrite.session != 0U)
    {
        refuse(request, Status::busy, "a settings write is in progress", {});
        return;
    }

    if (!mStation.idle())
    {
        refuse(request, Status::busy, "stop the scan before changing the channel plan", {});
        return;
    }

    if (!check_candidate(request, candidate, summary))
    {
        return;
    }

    const settings::Record& active = *mStorage.active;
    const std::uint8_t active_policy = active.present() ? active.summary.loss_policy : 0U;
    settings::Errors errors;
    errors.add(settings::field::loss_policy, Status::denied);

    if (mode == 0U && summary.loss_policy != active_policy)
    {
        refuse(request, Status::denied, "a volatile Apply cannot change the loss policy", errors.list());
        return;
    }

    if (active_policy != 0U && summary.loss_policy == 0U)
    {
        refuse(request, Status::denied, "a configured station cannot return to loss policy 0", errors.list());
        return;
    }

    if (mode == 1U && !mStorage.store->available())
    {
        refuse(request, Status::unavailable, "no settings storage on this board", {});
        return;
    }

    // The candidate becomes an immutable record with a new revision.
    settings::Record& staged = *mStorage.staging;
    staged.revision = mNextRevision++;
    staged.size = candidate.size();
    staged.summary = summary;
    std::copy(candidate.begin(), candidate.end(), staged.bytes.begin());
    settings::to_current_schema(staged); // a schema 1 candidate is held with the default link timeout

    reply(request, Phase::accepted, Status::ok, {});

    if (mode == 0U)
    {
        activate(staged);
        reply(request, Phase::completed, Status::ok, {});
        mIdentity.log("control: settings revision %u active (volatile)\r\n", static_cast<unsigned>(staged.revision));
        return;
    }

    start_write(request, true); // durable: persisted first, then activated
}

void Endpoint::answer_save_settings(const Request& request) noexcept
{
    ale1::Reader in{request.payload};
    const ScopeIn scope{in.u64(), in.u64(), in.u64(), in.u64(), in.u64()};

    if (!in.finished())
    {
        refuse(request, Status::invalid, "SaveSettings takes a Scope", {});
        return;
    }

    if (!check_scope(request, scope))
    {
        return;
    }

    if (!mStorage.active->present())
    {
        refuse(request, Status::unavailable, "no active settings record to save", {});
        return;
    }

    if (mWrite.session != 0U)
    {
        refuse(request, Status::busy, "a settings write is in progress", {});
        return;
    }

    if (mStorage.saved->revision == mStorage.active->revision)
    {
        reply(request, Phase::accepted, Status::ok, {}); // already the saved record
        reply(request, Phase::completed, Status::ok, {});
        return;
    }

    if (!mStorage.store->available())
    {
        refuse(request, Status::unavailable, "no settings storage on this board", {});
        return;
    }

    *mStorage.staging = *mStorage.active;
    reply(request, Phase::accepted, Status::ok, {});
    start_write(request, false);
}

void Endpoint::activate(const settings::Record& record) noexcept
{
    if (&record != mStorage.active)
    {
        *mStorage.active = record;
    }

    ++mCommandScope; // configuration activation (section 4)
    ++mSnapshotRevision;
    publish_config();
}

void Endpoint::start_write(const Request& request, const bool activate) noexcept
{
    if (!mStorage.store->begin(*mStorage.staging))
    {
        mSaveFailed = true;
        ++mSnapshotRevision;
        reply(request, Phase::failed, Status::persistence_failure, "the settings store could not start the write");
        return;
    }

    mWrite = {mSession, request.header, activate};
    ++mSnapshotRevision;
}

void Endpoint::progress_write() noexcept
{
    if (mWrite.session == 0U)
    {
        return;
    }

    const SettingsStore::Progress progress = mStorage.store->step();

    if (progress != SettingsStore::Progress::done && progress != SettingsStore::Progress::failed)
    {
        return;
    }

    const settings::Record& staged = *mStorage.staging;
    const bool done = progress == SettingsStore::Progress::done;
    const Phase phase = done ? Phase::completed : Phase::failed;
    const Status status = done ? Status::ok : Status::persistence_failure;

    if (done)
    {
        // Committed: activation follows even if the controller has gone.
        *mStorage.saved = staged;

        if (mWrite.activate)
        {
            activate(staged);
        }

        mSaveFailed = false;

        if (mWrite.header.operation == ale1::op::set_transmit_enabled)
        {
            mTxDisableLatched = false; // true: the explicit re-enable; false: the preference itself now inhibits
        }

        if (!mWrite.activate)
        {
            publish_config(); // an activation publishes its own
        }

        mIdentity.log("control: settings revision %u saved%s\r\n", static_cast<unsigned>(staged.revision), mWrite.activate ? " and active" : "");
    }
    else
    {
        // The other slot still holds the previous saved record.
        mSaveFailed = true;
        mIdentity.log("control: saving settings revision %u failed; the saved record is unchanged\r\n", static_cast<unsigned>(staged.revision));
    }

    if (mWrite.session == mSession)
    {
        const Request request{mWrite.header, {}};
        reply(request, phase, status, done ? std::string_view{} : "the card write failed; the saved record is unchanged");
    }

    mWrite = {};
    ++mSnapshotRevision;

    if (mDisableOwed.session != 0U)
    {
        const Write owed = mDisableOwed;
        mDisableOwed = {};
        write_tx_preference(Request{owed.header, {}}, false);

        if (mWrite.session != 0U)
        {
            mWrite.session = owed.session; // the reply goes to the session that asked
        }
    }
}

std::uint8_t Endpoint::persistence() const noexcept
{
    if (mWrite.session != 0U)
    {
        return persistence_saving;
    }

    if (mSaveFailed)
    {
        return persistence_failed;
    }

    return (mStorage.active->revision != mStorage.saved->revision) ? persistence_saved_not_active : persistence_clean;
}

void Endpoint::answer_read_events(const Request& request) noexcept
{
    ale1::Reader in{request.payload};
    const std::uint64_t cursor_boot = in.u64();
    const std::uint64_t next = in.u64();
    const std::uint8_t max_count = in.u8();
    const EventRing& ring = *mStorage.events;
    const std::uint64_t event_next = ring.next();
    const std::uint64_t first_retained = ring.first_retained();

    if (!in.finished() || max_count < 1U || max_count > 3U)
    {
        reply(request, Phase::rejected, Status::invalid, "ReadEvents: max_count is 1..3");
        return;
    }

    if (cursor_boot != mIdentity.boot)
    {
        reply(request, Phase::rejected, Status::cursor_reset_required, "cursor is for another boot");
        return;
    }

    if (next > event_next)
    {
        reply(request, Phase::rejected, Status::invalid, "cursor ahead of the event ring");
        return;
    }

    // 0 asks for the earliest retained; a cursor behind it lost the gap.
    const std::uint64_t from = std::max(next == 0U ? first_retained : next, first_retained);
    const std::uint64_t lost_before = (next != 0U && next < first_retained) ? first_retained - next : 0U;
    const std::uint64_t count = std::min<std::uint64_t>(max_count, event_next - from);

    Result result{*this, request, mSession};
    ale1::Writer& out = result.out();
    outcome(out, Phase::completed, Status::ok, {});
    out.u64(first_retained);
    out.u64(from + count); // next_cursor
    out.u64(lost_before);
    out.boolean(from + count < event_next); // has_more
    out.u8(static_cast<std::uint8_t>(count));

    for (std::uint64_t sequence = from; sequence < from + count; ++sequence)
    {
        const std::size_t length_at = out.reserve(2); // B(4096): its length, after the record
        const std::size_t record_start = out.size();
        encode_event(out, ring.at(sequence));
        out.patch_u16(length_at, static_cast<std::uint16_t>(out.size() - record_start));
    }

    result.finish();
}

void Endpoint::answer_stop_ale(const Request& request) noexcept
{
    if (request.payload.size() != 40U || !all_zero(request.payload))
    {
        reply(request, Phase::rejected, Status::invalid, "StopAle takes an all-zero Scope");
        return;
    }

    // Nothing transmits, so retiring receive and scan is the whole cleanup.
    reply(request, Phase::accepted, Status::ok, {});
    mStation.stop();
    reply(request, Phase::completed, Status::ok, {});
}

// A blocked command is rejected at admission (no accepted is sent).
bool Endpoint::admit(const Request& request, const Station::Blocker& blocker) noexcept
{
    if (blocker.inhibit == inhibit_none)
    {
        return true;
    }

    reply(request, Phase::rejected, (blocker.inhibit == inhibit_busy) ? Status::busy : Status::unavailable, blocker.reason);
    return false;
}

void Endpoint::answer_set_receive_enabled(const Request& request) noexcept
{
    ale1::Reader in{request.payload};
    const ScopeIn scope{in.u64(), in.u64(), in.u64(), in.u64(), in.u64()};
    const bool enable = in.boolean();

    if (!in.finished())
    {
        refuse(request, Status::invalid, "SetReceiveEnabled takes a Scope and a boolean", {});
        return;
    }

    if (!check_scope(request, scope, enable ? (need_epoch | need_command) : need_epoch) || !admit(request, mStation.receive_blocker(enable)))
    {
        return;
    }

    reply(request, Phase::accepted, Status::ok, {});
    mStation.set_receive(enable);
    reply(request, Phase::completed, Status::ok, {});
}

void Endpoint::answer_scan(const Request& request, const std::uint64_t now_us) noexcept
{
    ale1::Reader in{request.payload};
    const ScopeIn scope{in.u64(), in.u64(), in.u64(), in.u64(), in.u64()};
    const std::uint8_t action = in.u8(); // 0 start, 1 hold, 2 resume, 3 stop

    if (!in.finished() || action > 3U)
    {
        refuse(request, Status::invalid, "Scan takes a Scope and an action 0..3", {});
        return;
    }

    if (!check_scope(request, scope, need_epoch | need_command))
    {
        return;
    }

    if (action == 0U && mWrite.session != 0U && mWrite.activate)
    {
        refuse(request, Status::busy, "a new channel plan is being saved", {});
        return;
    }

    if (!admit(request, mStation.scan_blocker(action)))
    {
        return;
    }

    reply(request, Phase::accepted, Status::ok, {});
    const bool queued = action == 1U && mStation.scan_phase() == ScanPhase::tuning;
    mStation.scan(action, now_us);

    if (queued)
    {
        // Completed by finish_hold() once the channel being tuned is confirmed,
        // with the Scope of the channel it holds.
        mHoldCommand = {mSession, request.header, false};
        mStationChanges = mStation.changes();
        ++mSnapshotRevision;
        return;
    }

    if (action == 1U || action == 2U)
    {
        ++mCommandScope; // a hold context replaced (section 4)
    }

    // Start and resume: the intent is admitted; hold and stop: settled.  A
    // hold's Scope carries the channel it holds.
    reply(request, Phase::completed, Status::ok, {});
    mStationChanges = mStation.changes();
    ++mSnapshotRevision;
}

void Endpoint::answer_resume_after_loss(const Request& request, const std::uint64_t now_us) noexcept
{
    ale1::Reader in{request.payload};
    const ScopeIn scope{in.u64(), in.u64(), in.u64(), in.u64(), in.u64()};

    if (!in.finished())
    {
        refuse(request, Status::invalid, "ResumeAfterControllerLoss takes a Scope", {});
        return;
    }

    if (!check_scope(request, scope))
    {
        return;
    }

    reply(request, Phase::accepted, Status::ok, {});

    if (!mStorage.active->present() || mStorage.active->summary.loss_policy == 0U)
    {
        reply(request, Phase::failed, Status::denied, "no loss policy is configured");
        return;
    }

    // No loss hold: an idempotent no-op.
    if (mStation.resume_after_loss(now_us))
    {
        mIdentity.log("control: controller loss hold cleared\r\n");
    }

    reply(request, Phase::completed, Status::ok, {});
}

// SetTransmitEnabled (section 5): the saved TX preference.  Neither form
// keys anything: this station does not transmit yet, so TX stays held as
// output_not_ready whatever the preference.
void Endpoint::answer_set_transmit_enabled(const Request& request) noexcept
{
    ale1::Reader in{request.payload};
    const ScopeIn scope{in.u64(), in.u64(), in.u64(), in.u64(), in.u64()};
    const bool enable = in.boolean();

    if (!in.finished())
    {
        refuse(request, Status::invalid, "SetTransmitEnabled takes a Scope and a boolean", {});
        return;
    }

    if (enable)
    {
        enable_transmit(request, scope);
    }
    else
    {
        disable_transmit(request);
    }
}

// True: E,A, then the same durable transaction as ApplySettings with only the
// preference changed.  It cannot override another inhibit.
void Endpoint::enable_transmit(const Request& request, const ScopeIn& scope) noexcept
{
    if (!check_scope(request, scope))
    {
        return;
    }

    if (mWrite.session != 0U || mDisableOwed.session != 0U)
    {
        refuse(request, Status::busy, "a settings write is in progress", {});
        return;
    }

    const settings::Record& active = *mStorage.active;

    if (!active.present())
    {
        refuse(request, Status::unavailable, "no active settings record: apply settings first", {});
        return;
    }

    if (!mStorage.store->available())
    {
        refuse(request, Status::unavailable, "no settings storage on this board", {});
        return;
    }

    reply(request, Phase::accepted, Status::ok, {});

    if (active.summary.tx_preference && mStorage.saved->revision == active.revision && !mTxDisableLatched)
    {
        reply(request, Phase::completed, Status::ok, {}); // already the saved preference
        return;
    }

    write_tx_preference(request, true);
}

// False: an all-zero Scope and no other precondition.  New TX is inhibited
// at once; the record with the preference cleared is then saved, after any
// write already in progress.  Nothing transmits yet, so there is nothing to
// clean up.
void Endpoint::disable_transmit(const Request& request) noexcept
{
    if (!all_zero(request.payload.first(40U)))
    {
        refuse(request, Status::invalid, "SetTransmitEnabled(false) takes an all-zero Scope", {});
        return;
    }

    reply(request, Phase::accepted, Status::ok, {});
    mTxDisableLatched = true;
    mStation.abort_sound("TX was disabled");
    ++mSnapshotRevision;

    const settings::Record& active = *mStorage.active;
    const settings::Record& saved = *mStorage.saved;
    const bool active_off = !active.present() || !active.summary.tx_preference;
    const bool saved_off = !saved.present() || !saved.summary.tx_preference;

    if (active_off && saved_off)
    {
        mTxDisableLatched = false; // nothing to save: the preference already inhibits
        reply(request, Phase::completed, Status::ok, {});
        return;
    }

    if (mWrite.session != 0U)
    {
        mDisableOwed = {mSession, request.header, true};
        return;
    }

    write_tx_preference(request, false);
}

// Stage the active record with the preference set, under a new revision, and
// save it; it becomes active once committed.  A failed save leaves the
// active record (and a disable's latch) as they were.
void Endpoint::write_tx_preference(const Request& request, const bool enabled) noexcept
{
    if (!mStorage.store->available() || !mStorage.active->present())
    {
        mSaveFailed = true;
        ++mSnapshotRevision;
        reply(request, Phase::failed, Status::persistence_failure, "no settings storage: the preference is not saved");
        return;
    }

    settings::Record& staged = *mStorage.staging;
    staged = *mStorage.active;
    settings::set_tx_preference(staged, enabled);
    staged.revision = mNextRevision++;
    start_write(request, true);
    mIdentity.log("control: TX permission %s, saving as settings revision %u\r\n", enabled ? "on" : "off", static_cast<unsigned>(staged.revision));
}

// Sound (section 5): E,C,H, TX permitted, a held confirmed channel.
// Completed once the sounding has played and the radio is back in receive
// (finish_sound()).
void Endpoint::answer_sound(const Request& request, const std::uint64_t now_us) noexcept
{
    ale1::Reader in{request.payload};
    const ScopeIn scope{in.u64(), in.u64(), in.u64(), in.u64(), in.u64()};
    const std::uint8_t kind = in.u8(); // 0 TWAS, 1 TIS

    if (!in.finished() || kind > 1U)
    {
        refuse(request, Status::invalid, "Sound takes a Scope and a kind 0 (TWAS) or 1 (TIS)", {});
        return;
    }

    if (!check_scope(request, scope, need_epoch | need_command | need_channel))
    {
        return;
    }

    if (const std::uint16_t inhibit = tx_inhibit(); inhibit != inhibit_none)
    {
        reply(request, Phase::rejected, (inhibit == inhibit_busy) ? Status::busy : Status::unavailable,
              (inhibit == inhibit_permission_off) ? "TX permission is off" : "TX is held: read the Snapshot's inhibit");
        return;
    }

    if (!admit(request, mStation.sound_blocker()))
    {
        return;
    }

    reply(request, Phase::accepted, Status::ok, {});
    mSound = {mSession, request.header, false};
    mStation.sound(kind == 1U, now_us);
    mIdentity.log("control: sound %s requested on %u Hz\r\n", (kind == 1U) ? "TIS" : "TWAS", static_cast<unsigned>(mStation.confirmed_hz()));
    ++mSnapshotRevision;
}

void Endpoint::finish_sound() noexcept
{
    const Station::SoundOutcome outcome = mStation.take_sound_outcome();

    if (!outcome.done)
    {
        return;
    }

    if (outcome.ok)
    {
        mIdentity.log("control: sounding sent\r\n");
    }
    else
    {
        // The reason may be the modem core's text, not terminated here.
        std::array<char, 72> why{};
        std::copy_n(outcome.why.begin(), std::min(outcome.why.size(), why.size() - 1U), why.begin());
        mIdentity.log("control: sounding failed: %s\r\n", why.data());
    }

    if (mSound.session != 0U && mSound.session == mSession)
    {
        reply(Request{mSound.header, {}}, outcome.ok ? Phase::completed : Phase::failed, outcome.ok ? Status::ok : Status::station_failure, outcome.why);
    }

    mSound = {};
    ++mSnapshotRevision;
}

// A queued Scan(hold) ends when the tune it waited for does.
void Endpoint::finish_hold() noexcept
{
    const Station::SoundOutcome outcome = mStation.take_hold_outcome();

    if (!outcome.done)
    {
        return;
    }

    if (outcome.ok)
    {
        ++mCommandScope; // a hold context replaced (section 4)
    }

    if (mHoldCommand.session != 0U && mHoldCommand.session == mSession)
    {
        reply(Request{mHoldCommand.header, {}}, outcome.ok ? Phase::completed : Phase::failed, outcome.ok ? Status::ok : Status::cancelled, outcome.why);
    }

    mHoldCommand = {};
    ++mSnapshotRevision;
}

// Every advertised station operation has its own handler: anything else is
// not supported.
void Endpoint::answer_station_command(const Request& request) noexcept
{
    reply(request, Phase::rejected, Status::unsupported, "operation not supported by this station");
}

// Events -------------------------------------------------------------------

std::uint64_t Endpoint::publish(Event event) noexcept
{
    // Receive-derived kinds without a placed capture carry their publication
    // time; everything else happens now.
    if (event.time_basis != basis_capture)
    {
        event.monotonic_us = mNowUs;
        event.time_basis = (event.kind == event_reception || event.kind == event_peer_lqa) ? basis_publication : basis_occurrence;
        event.has_time_uncertainty = false;
    }

    event.channel_generation = mStation.channel_generation();
    const std::uint64_t at = event.monotonic_us;

    // UTC frozen now, at the event's time: the mapping that covers that
    // instant, if one does.  Never for publication time, which is not RF
    // time.  Its uncertainty adds the timestamp's to the mapping's.
    const auto covers = [at](const Mapping& m) { return m.present && at >= m.anchor_us && at < m.valid_until_us; };
    const Mapping* const mapping = covers(mMapping) ? &mMapping : (covers(mEarlier) ? &mEarlier : nullptr);

    if (event.time_basis != basis_publication && mapping != nullptr)
    {
        event.has_utc = true;
        event.unix_ms = mapping->anchor_unix_ms + static_cast<std::int64_t>((at - mapping->anchor_us) / 1'000U);
        event.utc_revision = mapping->revision;
        event.has_uncertainty = mapping->has_uncertainty;
        event.uncertainty_ms = mapping->uncertainty_ms + (event.has_time_uncertainty ? (event.time_uncertainty_us + 999U) / 1'000U : 0U);
    }

    const std::uint64_t sequence = mStorage.events->publish(event);
    ++mSnapshotRevision;
    return sequence;
}

// A7-0's receptions (link/rx_shared.hpp), in the order it posted them.  Each
// heard while receive is on becomes a reception event; the rest are let go.
void Endpoint::ingest_receptions() noexcept
{
    rx_shared::Region* const shared = rx_shared::region();

    if (shared == nullptr || shared->magic != rx_shared::magic)
    {
        return;
    }

    for (std::size_t n = 0; n < rx_shared::reception_slots; ++n)
    {
        rx_shared::ReceptionSlot& slot = shared->receptions[mNextReceptionSlot];

        if (slot.full == 0U)
        {
            return;
        }

        std::atomic_thread_fence(std::memory_order_seq_cst); // full before the slot it covers

        if (mStation.receive_phase() != ReceivePhase::stopped && mStorage.receptions != nullptr)
        {
            Event event{};
            event.kind = event_reception;
            place_capture(shared->audio, slot, event);
            const std::uint64_t sequence = publish(event);
            mStorage.receptions->put(sequence, make_reception_record(slot.kind, slot.origin.data(), slot.destination.data(), slot.end_segment, slot.end_sample, slot.details,
                                                                     mStation.confirmed_hz()));
            feed_link(slot, sequence);
        }

        std::atomic_thread_fence(std::memory_order_seq_cst); // the slot read before it is freed
        slot.full = 0U;
        mNextReceptionSlot = (mNextReceptionSlot + 1U) % rx_shared::reception_slots;
    }
}

// When the reception ended, from its sample position.  A7-0's decoder opens
// at segment 1 and is told each new segment at sample 0, which the M4 writes
// at the ring's segment_head, so in the ring's current segment the end lies
// at segment_head + end_sample.  An earlier segment can't be placed (its
// samples since are not known): the event keeps its publication time.
void Endpoint::place_capture(const rx_shared::AudioRing& ring, const rx_shared::ReceptionSlot& slot, Event& event) const noexcept
{
    const std::uint32_t segment = ring.segment;
    std::atomic_thread_fence(std::memory_order_seq_cst); // segment before what it covers
    const std::uint32_t segment_head = ring.segment_head;
    const std::uint32_t head = ring.head;
    std::atomic_thread_fence(std::memory_order_seq_cst);

    if (segment == 0U || ring.segment != segment || slot.end_segment != segment)
    {
        return; // not placed: the ring moved on while it was read, or another segment
    }

    // Modulo 2^32, as head is: a segment may outlast 2^32 samples (24.8 h).
    const std::uint32_t behind = head - segment_head - static_cast<std::uint32_t>(slot.end_sample);
    const std::uint64_t behind_us = static_cast<std::uint64_t>(behind) * 1'000'000U / capture_rate_hz;

    if (behind > capture_behind_max || behind_us > mNowUs)
    {
        return;
    }

    event.monotonic_us = mNowUs - behind_us;
    event.time_basis = basis_capture;
    event.has_time_uncertainty = true;
    event.time_uncertainty_us = capture_uncertainty_us;
}

// Reception (section 9), from its record.
void Endpoint::encode_reception(ale1::Writer& out, const Event& event) const noexcept
{
    const ReceptionRecord& r = mStorage.receptions->at(event.sequence);
    const settings::Record& active = *mStorage.active;

    out.u8(r.kind);
    out.text(active.present() ? active.summary.own_address() : std::string_view{});
    out.text(std::string_view{r.origin.data()});
    out.text(std::string_view{r.destination.data()});
    out.text({}); // channel_id
    out.absent(); // declared_hz

    if (r.confirmed_hz != 0U)
    {
        out.boolean(true);
        out.u64(r.confirmed_hz);
    }
    else
    {
        out.absent();
    }

    out.u8(r.conclusion);
    out.u16(r.flags);
    out.boolean(true); // first_sample
    out.u64(r.segment);
    out.u64(r.first_sample);
    out.u8(r.raw_word_count);

    for (std::size_t i = 0; i < r.raw_word_count; ++i)
    {
        out.u32(r.raw_words[i]);
    }

    out.u32(r.raw_words_omitted);
    out.u8(r.command_count);

    for (std::size_t i = 0; i < r.command_count; ++i)
    {
        const ReceptionRecord::Command& c = r.commands[i];
        out.u8(c.kind);
        out.u32(c.raw_word);
        out.boolean(c.valid);
        out.text(std::string_view{c.text.data()});

        if (!c.has_lqa)
        {
            out.absent();
            continue;
        }

        out.boolean(true);
        out.boolean(c.lqa_requested);

        for (const auto& [present, value] : {std::pair{c.has_ber, c.ber}, std::pair{c.has_sinad, c.sinad}, std::pair{c.has_multipath, c.multipath}})
        {
            if (present)
            {
                out.boolean(true);
                out.u8(value);
            }
            else
            {
                out.absent();
            }
        }
    }

    if (r.has_quality)
    {
        out.boolean(true);
        out.u8(r.mean_votes);
        out.u32(r.accepted_words);
    }
    else
    {
        out.absent();
    }

    if (r.has_snr)
    {
        out.boolean(true);
        out.f64(r.snr_db);
        out.u32(r.signal_symbols);
        out.u32(r.baseline_symbols);
    }
    else
    {
        out.absent();
    }
}

void Endpoint::publish_config() noexcept
{
    Event event{};
    event.kind = event_config_change;
    event.active_revision = mStorage.active->revision;
    event.saved_revision = mStorage.saved->revision;
    event.active_policy = mStorage.active->present() ? mStorage.active->summary.loss_policy : 0U;
    event.saved_policy = mStorage.saved->present() ? mStorage.saved->summary.loss_policy : 0U;
    event.persistence = persistence();
    publish(event);
}

void Endpoint::publish_notice(const Station::Notice& notice) noexcept
{
    if (!notice.present)
    {
        return;
    }

    Event event{};
    event.kind = event_health;
    event.severity = notice.severity;
    event.status = notice.status;
    event.inhibit = notice.inhibit;
    event.diagnostic = notice.diagnostic;
    publish(event);
}

// An EventRecord: EventMeta, then the kind's body (section 9).
void Endpoint::encode_event(ale1::Writer& out, const Event& event) const noexcept
{
    out.u16(event.kind);
    out.u64(mIdentity.boot);
    out.u64(event.sequence);
    out.u64(station_epoch);
    const bool heard = event.kind == event_reception && mStorage.receptions != nullptr;
    out.u64(heard ? 1U : 0U); // input_epoch: the radio's receive audio
    out.u64(event.channel_generation);

    if (heard) // sample position: where the reception ended
    {
        const ReceptionRecord& record = mStorage.receptions->at(event.sequence);
        out.boolean(true);
        out.u64(record.segment);
        out.u64(record.end_sample);
    }
    else
    {
        out.absent();
    }

    // The time and its basis as published (section 9); UTC only for basis
    // 0 or 1, which publish() already decided.
    out.u64(event.monotonic_us);
    out.u8(event.time_basis);

    if (event.has_time_uncertainty)
    {
        out.boolean(true);
        out.u32(event.time_uncertainty_us);
    }
    else
    {
        out.absent(); // unknown
    }

    if (event.has_utc)
    {
        out.boolean(true);
        out.i64(event.unix_ms);
        out.u8(utc_source_pc_estimate);
        out.u64(event.utc_revision);

        if (event.has_uncertainty)
        {
            out.boolean(true);
            out.u32(event.uncertainty_ms);
        }
        else
        {
            out.absent();
        }
    }
    else
    {
        out.absent();
    }

    out.u8(0); // source: live

    if (heard)
    {
        encode_reception(out, event);
        return;
    }

    if (event.kind == event_link_transition)
    {
        encode_link_transition(out, event.transition);
        return;
    }

    if (event.kind == event_peer_lqa)
    {
        encode_peer_lqa(out, event.peer_report);
        return;
    }

    if (event.kind == event_config_change)
    {
        out.u64(event.active_revision);
        out.u64(event.saved_revision);
        out.u8(event.active_policy);
        out.u8(event.saved_policy);
        out.u8(event.persistence);
        return;
    }

    out.u8(event.severity);
    out.u16(event.status);
    out.u16(event.inhibit);
    out.text(prefix(event.diagnostic, 160));
}

// Encoding -----------------------------------------------------------------

void Endpoint::reply(const Request& request, const Phase phase, const Status status, const std::string_view diagnostic, const std::span<const settings::FieldError> errors) noexcept
{
    Result result{*this, request, mSession};
    outcome(result.out(), phase, status, diagnostic, errors);
    result.finish();
}

void Endpoint::scope(ale1::Writer& out) const noexcept
{
    out.u64(station_epoch);
    out.u64(mCommandScope);
    out.u64(mStorage.active->revision); // 0: no active settings
    out.u64(mStation.channel_generation());
    out.u64(mStation.link_epoch());
}

void Endpoint::outcome(ale1::Writer& out, const Phase phase, const Status status, const std::string_view diagnostic, const std::span<const settings::FieldError> errors) const noexcept
{
    out.u8(static_cast<std::uint8_t>(phase));
    out.u16(static_cast<std::uint16_t>(status));
    scope(out);
    out.u64(mStorage.saved->revision);
    out.text(prefix(diagnostic, 160));
    out.u8(static_cast<std::uint8_t>(errors.size()));

    for (const settings::FieldError& error : errors)
    {
        out.u16(error.field);

        if (error.element.empty())
        {
            out.absent();
        }
        else
        {
            out.boolean(true);
            out.text(error.element);
        }

        if (error.has_member)
        {
            out.boolean(true);
            out.u8(error.member);
        }
        else
        {
            out.absent();
        }

        out.u16(static_cast<std::uint16_t>(error.status));
    }
}

void Endpoint::clock_status(ale1::Writer& out) const noexcept
{
    out.u64(mUtcRevision);

    if (!mMapping.present)
    {
        out.absent();
        return;
    }

    out.boolean(true);
    out.u64(mUtcRevision); // the mapping's revision is the ClockStatus revision
    out.u64(mMapping.anchor_us);
    out.i64(mMapping.anchor_unix_ms);

    if (mMapping.has_uncertainty)
    {
        out.boolean(true);
        out.u32(mMapping.uncertainty_ms);
    }
    else
    {
        out.absent();
    }

    out.absent(); // rate uncertainty: this clock is not qualified
    out.u64(mMapping.valid_until_us);
    out.u8(utc_source_pc_estimate);
}

// Why policy forbids transmitting (tx_policy.hpp): the record, the TX
// preference, a latched disable and a controller-loss hold. None when TX is
// permitted, whether or not the transmit path is ready at this moment.
std::uint16_t Endpoint::tx_policy_inhibit() const noexcept
{
    return ale_station::tx_policy_inhibit(*mStorage.active, mTxDisableLatched, mSaveFailed, mStation.hold());
}

// Why the station may not transmit now (Inhibit, section 4); none when it may.
std::uint16_t Endpoint::tx_inhibit() const noexcept
{
    return ale_station::tx_inhibit(tx_policy_inhibit(), mStation.transmit_ready());
}

void Endpoint::snapshot(ale1::Writer& out) const noexcept
{
    const settings::Record& active = *mStorage.active;
    const settings::Record& saved = *mStorage.saved;
    const bool configured = active.present() && active.summary.loss_policy != 0U;
    const bool writing = mWrite.session != 0U;
    const Station& station = mStation;
    const auto hold = static_cast<std::uint8_t>(station.hold());
    const std::uint16_t tx_inhibit = this->tx_inhibit();

    out.u64(mSnapshotRevision);
    scope(out);
    out.u64(saved.revision);
    out.u8(static_cast<std::uint8_t>(station.receive_phase()));
    out.u8(static_cast<std::uint8_t>(station.scan_phase()));
    out.u8(static_cast<std::uint8_t>(station.link_phase()));
    out.u8(0); // message: idle (no linked messages yet)

    if (station.has_channel())
    {
        out.boolean(true);
        out.u8(station.channel_index());
    }
    else
    {
        out.absent();
    }

    if (active.present() && active.summary.has_group)
    {
        out.boolean(true);
        out.u8(active.summary.group);
    }
    else
    {
        out.absent();
    }

    out.text(prefix(station.link_peer(), 15)); // peer

    if (station.exchange() != 0U) // current_exchange
    {
        out.boolean(true);
        out.u64(station.exchange());
    }
    else
    {
        out.absent();
    }

    for (const std::uint32_t hz : {station.requested_hz(), station.confirmed_hz()})
    {
        if (hz != 0U)
        {
            out.boolean(true);
            out.u64(hz);
        }
        else
        {
            out.absent();
        }
    }

    out.boolean(active.present() && active.summary.tx_preference);
    out.boolean(tx_inhibit == inhibit_none); // tx_effective
    out.u16(tx_inhibit);
    out.u8(!station.radio_attached() ? readiness_unavailable : (station.radio_ready() ? readiness_ready : readiness_not_ready)); // rx
    out.u8(!station.radio_attached() ? readiness_unavailable : (station.transmit_ready() ? readiness_ready : readiness_not_ready)); // tx
    out.u8(0); // cleanup: none
    out.u8(configured ? hold : hold_policy_unconfigured);
    out.u8(persistence());
    out.u8(active.present() ? active.summary.loss_policy : 0U);
    out.u8(saved.present() ? saved.summary.loss_policy : 0U);
    if (const auto& lqa = station.peer_lqa(); lqa) // peer_lqa
    {
        const auto measured = [&out](const std::uint32_t value, const std::uint32_t last) {
            if (value <= last)
            {
                out.boolean(true);
                out.u8(static_cast<std::uint8_t>(value));
            }
            else
            {
                out.absent();
            }
        };
        out.boolean(true);
        out.boolean(lqa->report_requested);
        measured(lqa->ber, 30U);
        measured(lqa->sinad, 30U);
        measured(lqa->multipath, 6U);
    }
    else
    {
        out.absent();
    }

    // Pending: the settings write, the Sound and a queued hold, each accepted.
    out.u8(static_cast<std::uint8_t>((writing ? 1U : 0U) + ((mSound.session != 0U) ? 1U : 0U) + ((mHoldCommand.session != 0U) ? 1U : 0U)));

    for (const Write* pending : {&mWrite, &mSound, &mHoldCommand})
    {
        if (pending->session != 0U)
        {
            out.u64(pending->session);
            out.u64(pending->header.id);
            out.u16(pending->header.operation);
            out.u8(static_cast<std::uint8_t>(Phase::accepted));
        }
    }

    out.u64(mStorage.events->next());
    out.u64(mStorage.events->first_retained());
    out.u64(0); // event_dropped

    // The radio's receive audio, as the control core forwarded it to A7-0.
    const rx_shared::Region* const shared = rx_shared::region();
    out.u64((shared != nullptr) ? shared->audio.head : 0U);                                     // source_frames
    out.u64((shared != nullptr) ? shared->audio.gap_events : 0U);                               // source_gap_events
    out.u64((shared != nullptr) ? shared->reception_drops + shared->audio.dropped_samples : 0U); // observation_drops

    out.u8(static_cast<std::uint8_t>(actions.size()));

    for (const Action& action : actions)
    {
        std::uint16_t reason = inhibit_none;

        switch (action.operation)
        {
        case ale1::op::apply_settings:
            reason = (writing || !station.idle()) ? inhibit_busy : ((action.variant == 1U && !mStorage.store->available()) ? inhibit_runtime_fault : inhibit_none);
            break;
        case ale1::op::save_settings:
            reason = writing ? inhibit_busy : (!active.present() ? inhibit_station_unconfigured : (!mStorage.store->available() ? inhibit_runtime_fault : inhibit_none));
            break;
        case ale1::op::set_receive_enabled:
            reason = station.receive_blocker(action.variant == 1U).inhibit;
            break;
        case ale1::op::scan:
            reason = (action.variant == 0U && writing && mWrite.activate) ? inhibit_busy : station.scan_blocker(action.variant).inhibit;
            break;
        case ale1::op::set_transmit_enabled: // disable is always available
            if (action.variant == 1U)
            {
                reason = (writing || mDisableOwed.session != 0U) ? inhibit_busy
                                                                 : (!active.present() ? inhibit_station_unconfigured
                                                                                      : (!mStorage.store->available() ? inhibit_runtime_fault : inhibit_none));
            }
            break;
        case ale1::op::sound:
            reason = (tx_inhibit != inhibit_none) ? tx_inhibit : station.sound_blocker().inhibit;
            break;
        case ale1::op::call:
            reason = (tx_inhibit != inhibit_none) ? tx_inhibit : station.call_blocker().inhibit;
            break;
        case ale1::op::unlink:
            reason = station.unlink_blocker().inhibit;
            break;
        case ale1::op::resume_after_controller_loss:
            reason = configured ? inhibit_none : inhibit_policy_unconfigured;
            break;
        default: // StopAle
            break;
        }

        out.u16(action.operation);
        out.u8(action.variant);
        out.boolean(reason == inhibit_none);
        out.u16(reason);
    }

    out.text(prefix(station.detail(), 160));
    clock_status(out);
}

void Endpoint::hello_info(ale1::Writer& out) const noexcept
{
    out.u8(ale1::major);
    out.u8(mMinor);
    out.u64(mTransportEpoch);
    out.bytes(mIdentity.device_id);
    out.text(prefix(mIdentity.firmware, 63));
    out.text(prefix(mIdentity.core, 63));
    out.text("receive-scan-sound"); // station revision: receives, scans and sounds; no calls yet

    out.u8(settings::max_channels); // limits
    out.u8(settings::max_groups);
    out.u8(settings::max_members);
    out.u8(15); // address
    out.u8(90); // AMD

    const bool radio = radio_offered();
    out.u8(static_cast<std::uint8_t>(capabilities.size() + (radio ? 2U : 0U)));

    for (const Capability& capability : capabilities)
    {
        out.u16(capability.operation);
        out.u16(capability.variants);
    }

    if (radio) // after ReadEvents (0030): the list stays sorted
    {
        out.u16(ale1::op::read_radio);
        out.u16(0x1);
        out.u16(ale1::op::apply_radio);
        out.u16(0x1);
    }

    out.u16(ale1::station_features(mMinor)); // bit 0, the parked TX frequency; bit 4 in a 1.2 session, the link timeout
#if CONTROL_RECEPTIONS
    out.u16(0x00F5); // event kinds: reception, link_transition, peer_lqa, config_change, health, gap
#else
    out.u16(0x00E1); // event kinds: reception, config_change, health, gap (the mandatory ones)
#endif
    out.u32(1'000);  // heartbeat ms
    out.u32(3'000);  // loss ms
    out.u32(static_cast<std::uint32_t>(ale1::payload_max));
    out.u16(4'096);   // event record max
    out.u8(3);        // event batch max
    out.u16(0);       // mutation cache count: no outcomes are kept
    out.u32(0);       // mutation cache ms
    out.u16(static_cast<std::uint16_t>(EventRing::capacity)); // event ring count
}

// The current mapping ends at `at` (an invalidation, expiry or a newer
// anchor) and is kept for events captured before then; any older is gone.
void Endpoint::close_mapping(const std::uint64_t at) noexcept
{
    mEarlier = mMapping;
    mEarlier.valid_until_us = std::min(mEarlier.valid_until_us, at);
    mMapping = {};
}

void Endpoint::expire_utc(const std::uint64_t now_us) noexcept
{
    if (mMapping.present && now_us >= mMapping.valid_until_us)
    {
        close_mapping(now_us);
        ++mUtcRevision;
        mUtcChangedUs = now_us;
        ++mSnapshotRevision;
    }
}

} // namespace ale_station
