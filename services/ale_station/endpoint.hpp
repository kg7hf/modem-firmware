/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The ALE1 v1.0 station endpoint: the embedded end of modem-terminal's
// remote ALE connection over the PC link (link/pc_link.hpp).
//
// What it does today, per the wire reference
// (modem-terminal docs/AI/design/modem.terminal.remote-ale-wire.md):
//   - the transport reset: a new link generation (the PC drove DTR low, or
//     USB reset/removal) revokes the session, discards every partial frame
//     and staged byte, and advances transport_epoch; once the PC holds DTR
//     high again it sends TransportReady every 250 ms until Hello;
//   - Hello, the session and its 3 s heartbeat lease, request-ID high-water
//     marks (a reused request ID is never executed; it gets unknown);
//   - Heartbeat, GetSnapshot, GetRequestResult, Detach, GetTime, SetUtc and
//     ReadEvents (the event ring: config changes and health);
//   - the Settings record (sections 5 and 7): ReadSettings (active, saved),
//     ValidateSettings, ApplySettings (volatile and durable) and
//     SaveSettings, with the saved record in a SettingsStore.  At start
//     load_saved() installs the saved record as the active one, stopped;
//   - framing: a bad header, an oversized length or a frame left incomplete
//     for 5 s ends the session; the endpoint then ignores the stream until
//     the PC resets it.
//
//   - the station (station.hpp): SetReceiveEnabled, Scan (start, hold,
//     resume, stop), StopAle and ResumeAfterControllerLoss, with the loss
//     policy applied when the session ends.
//
// SetTransmitEnabled sets the saved TX preference (true: a durable write of
// the active record with only that field changed; false: TX inhibited at
// once, then the same write with it cleared, cutting a sounding short).
//
// Sound (TWAS or TIS) on a held, confirmed channel, with TX permitted: the
// station has the modem core render it and the radio service key, play and
// unkey (station.hpp); completed once it has played and the radio is back in
// receive.  Call and the linked operations are not advertised yet.  Events are read with
// ReadEvents; none are pushed.
//
// One instance, serviced from one task (service()); only load_saved()
// blocks.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "ale1_wire.hpp"
#include "link/pc_link.hpp"
#include "link/rx_shared.hpp"
#include "settings.hpp"
#include "settings_store.hpp"
#include "events.hpp"
#include "radio_store.hpp"
#include "reception_store.hpp"
#include "link/radio_tuner.hpp"
#include "link/rx_shared.hpp"
#include "station.hpp"
#include "tx_policy.hpp"

namespace ale_station
{

class Endpoint
{
public:
    using Log = void (*)(const char* format, ...) noexcept;

    struct Identity
    {
        std::span<const std::uint8_t> device_id; // 1..32 stable bytes
        std::uint64_t boot;                      // nonzero, new on every restart
        std::string_view firmware;               // the installed build, for HelloInfo
        std::string_view core;                   // the modem core it was built with, for HelloInfo
        Log log;
    };

    // The settings records (each about 10 KB, so the caller places them)
    // and the store for the saved one.
    struct Storage
    {
        settings::Record* active;
        settings::Record* saved;
        settings::Record* staging; // a record being written
        SettingsStore* store;
        EventRing* events; // cleared by the caller (EventRing::clear())
        ReceptionStore* receptions; // the reception events' bodies; nullptr: none kept
        RadioStore* radio_store; // the saved radio setup; nullptr: none kept (automatic)
    };

    // rx holds one complete frame (ale1::frame_max bytes); tx holds the
    // encoded results of one request (a SettingsRecord: tx_min bytes).
    static constexpr std::size_t tx_min = 12 * 1024;

    // tuner: the radio's, or nullptr on a board without one.
    Endpoint(std::span<std::uint8_t> rx, std::span<std::uint8_t> tx, const Identity& identity, const Storage& storage, const radio_tuner::Tuner* tuner,
             RenderClient* render) noexcept;

    // Install the saved record (if a valid one is stored) as the active
    // one.  Blocks on the store; call once, before service().
    void load_saved() noexcept;

    // Do the work that is due: transport reset, lease expiry, the store,
    // output, TransportReady, and up to four requests.  now_us is monotonic.
    void service(const pc_link::Link& link, std::uint64_t now_us) noexcept;

private:
    struct Request
    {
        ale1::Header header;
        std::span<const std::uint8_t> payload;
    };

    struct Mapping
    {
        bool present = false;
        std::uint64_t anchor_us = 0;
        std::int64_t anchor_unix_ms = 0;
        bool has_uncertainty = false;
        std::uint32_t uncertainty_ms = 0;
        std::uint64_t valid_until_us = 0;
        std::uint64_t revision = 0; // the UTC revision that installed it
    };

    struct Anchor // a GetTime measurement SetUtc can refer to
    {
        std::uint64_t request = 0; // 0: empty
        std::uint64_t anchor_us = 0;
    };

    struct Write // an admitted ApplySettings(durable), SaveSettings or SetTransmitEnabled
    {
        std::uint64_t session = 0; // 0: none in progress
        ale1::Header header{};
        bool activate = false; // Apply: the staged record becomes active too
    };

    struct ScopeIn
    {
        std::uint64_t epoch, command, config, channel, link;
    };

    // The Scope fields a command's preconditions name (section 4).
    enum Need : unsigned
    {
        need_epoch = 1U,
        need_command = 2U,
        need_config = 4U,
        need_channel = 8U,
        need_link = 16U,
    };

    // Transport and framing.
    void transport_reset(std::uint32_t generation, std::uint64_t now_us) noexcept;
    void framing_failure(const char* why) noexcept;
    void revoke(const char* why) noexcept;
    void flush(const pc_link::Link& link) noexcept;
    void receive(const pc_link::Link& link, std::uint64_t now_us) noexcept;
    void queue_ready() noexcept;

    // Requests.
    void dispatch(const Request& request, std::uint64_t now_us) noexcept;
    void answer_hello(const Request& request, std::uint64_t now_us) noexcept;
    void answer_duplicate(const Request& request) noexcept;
    void answer_session_request(const Request& request, std::uint64_t now_us) noexcept;
    void answer_get_snapshot(const Request& request) noexcept;
    void answer_get_request_result(const Request& request) noexcept;
    void answer_get_time(const Request& request, std::uint64_t now_us) noexcept;
    void answer_set_utc(const Request& request, std::uint64_t now_us) noexcept;
    void answer_read_settings(const Request& request) noexcept;
    void answer_validate_settings(const Request& request) noexcept;
    void answer_apply_settings(const Request& request) noexcept;
    void answer_save_settings(const Request& request) noexcept;
    void answer_read_events(const Request& request) noexcept;
    void answer_stop_ale(const Request& request) noexcept;
    void answer_set_receive_enabled(const Request& request) noexcept;
    void answer_scan(const Request& request, std::uint64_t now_us) noexcept;
    void answer_resume_after_loss(const Request& request, std::uint64_t now_us) noexcept;
    void answer_set_transmit_enabled(const Request& request) noexcept;
    void enable_transmit(const Request& request, const ScopeIn& scope) noexcept;
    void disable_transmit(const Request& request) noexcept;
    void write_tx_preference(const Request& request, bool enabled) noexcept;
    void answer_sound(const Request& request, std::uint64_t now_us) noexcept;
    void finish_sound() noexcept;
    void finish_hold() noexcept;

    // Calls (endpoint_link.cpp).
    void answer_call(const Request& request, std::uint64_t now_us) noexcept;
    void answer_unlink(const Request& request, std::uint64_t now_us) noexcept;
    void finish_link() noexcept;
    void publish_link() noexcept;
    void feed_link(const rx_shared::ReceptionSlot& slot, std::uint64_t reception_sequence) noexcept;
    void encode_link_transition(ale1::Writer& out, const LinkTransition& t) const noexcept;
    void encode_peer_lqa(ale1::Writer& out, const PeerReport& r) const noexcept;
    [[nodiscard]] bool answer_permitted() const noexcept;
    [[nodiscard]] std::uint16_t tx_policy_inhibit() const noexcept;
    [[nodiscard]] std::uint16_t tx_inhibit() const noexcept;
    void answer_station_command(const Request& request) noexcept;

    // ALE1 1.1, the radio (endpoint_radio.cpp).
    [[nodiscard]] bool radio_offered() const noexcept;
    void start_radio() noexcept;
    [[nodiscard]] std::uint16_t radio_apply_inhibit() const noexcept;
    void answer_read_radio(const Request& request) noexcept;
    void answer_apply_radio(const Request& request) noexcept;
    [[nodiscard]] bool admit(const Request& request, const Station::Blocker& blocker) noexcept;

    // Settings.
    void refuse(const Request& request, ale1::Status status, std::string_view diagnostic, std::span<const settings::FieldError> errors) noexcept;
    [[nodiscard]] bool check_scope(const Request& request, const ScopeIn& scope, unsigned need = need_epoch | need_config) noexcept;
    [[nodiscard]] bool check_candidate(const Request& request, std::span<const std::uint8_t> candidate, settings::Summary& summary) noexcept;
    void activate(const settings::Record& record) noexcept;
    void start_write(const Request& request, bool activate) noexcept;
    void progress_write() noexcept;
    [[nodiscard]] std::uint8_t persistence() const noexcept;

    // Events.
    std::uint64_t publish(Event event) noexcept; // its sequence number
    void ingest_receptions() noexcept;
    void place_capture(const rx_shared::AudioRing& ring, const rx_shared::ReceptionSlot& slot, Event& event) const noexcept;
    void encode_reception(ale1::Writer& out, const Event& event) const noexcept;
    void publish_config() noexcept;
    void publish_notice(const Station::Notice& notice) noexcept;
    void encode_event(ale1::Writer& out, const Event& event) const noexcept;

    // Encoding.
    class Result;
    void outcome(ale1::Writer& out, ale1::Phase phase, ale1::Status status, std::string_view diagnostic, std::span<const settings::FieldError> errors = {}) const noexcept;
    void scope(ale1::Writer& out) const noexcept;
    void clock_status(ale1::Writer& out) const noexcept;
    void snapshot(ale1::Writer& out) const noexcept;
    void hello_info(ale1::Writer& out) const noexcept;
    void reply(const Request& request, ale1::Phase phase, ale1::Status status, std::string_view diagnostic, std::span<const settings::FieldError> errors = {}) noexcept;
    void close_mapping(std::uint64_t at) noexcept;
    void expire_utc(std::uint64_t now_us) noexcept;

    std::span<std::uint8_t> mRx;
    std::span<std::uint8_t> mTx;
    Identity mIdentity;

    // Transport.
    std::uint32_t mGeneration = 0;
    std::uint64_t mTransportEpoch = 0;
    bool mSendReady = false;  // a fresh reset, awaiting Hello
    bool mDiscarding = false; // after a framing failure, until the next reset
    std::uint64_t mNextReadyUs = 0;
    std::size_t mRxUsed = 0;
    std::uint64_t mFrameStartUs = 0;
    ale1::Header mRxHeader{};
    std::size_t mTxUsed = 0;
    std::size_t mTxSent = 0;

    // Session.
    std::uint64_t mSession = 0; // 0: none
    std::uint64_t mLastSession = 0;
    std::uint64_t mLeaseUntilUs = 0;
    std::uint64_t mHighWater = 0;
    std::uint64_t mHelloId = 0;
    std::uint8_t mHelloBytes = 0;
    std::array<std::uint8_t, 112> mHello{};
    std::array<Anchor, 4> mAnchors{};

    // Clock (UTC mapping from the PC).
    std::uint64_t mUtcRevision = 0;
    std::uint64_t mUtcChangedUs = 0;
    Mapping mMapping{};
    // The mapping before it, closed where it ended (a reception is stamped
    // after it was heard, perhaps before the newest anchor).
    Mapping mEarlier{};

    // Station.
    Storage mStorage;
    Station mStation;
    std::uint64_t mStationChanges = 0;
    std::uint64_t mNowUs = 0; // the current service call's time

    // The radio (ALE1 1.1).
    std::uint8_t mMinor = ale1::minor; // the session's negotiated minor version
    RadioRecord mRadio{};              // the saved radio setup; revision 0: none (automatic)
    bool mRadioStarted = false;        // the setup has been handed to the radio service
    std::uint64_t mCommandScope = 1;
    std::uint64_t mNextRevision = 1; // configuration revisions: allocated once, never reused
    bool mSaveFailed = false;        // the last write failed
    Write mWrite{};
    Write mDisableOwed{}; // SetTransmitEnabled(false) admitted during another write: its write follows that one
    Write mSound{};       // the Sound in progress (activate unused)
    Write mHoldCommand{}; // a Scan(hold) queued for the channel being tuned (activate unused)
    Write mLinkCommand{}; // the Call or Unlink awaiting its outcome (activate unused)

    // SetTransmitEnabled(false) inhibits new TX at once, before its record is
    // saved; a failed save leaves it latched (save_failed_disable) until a
    // successful SetTransmitEnabled(true).
    bool mTxDisableLatched = false;
    std::size_t mNextReceptionSlot = 0; // A7-0's reception slots, read in order
    std::uint64_t mSnapshotRevision = 1;
};

} // namespace ale_station
