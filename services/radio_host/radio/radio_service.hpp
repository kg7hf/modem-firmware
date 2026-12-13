/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The radio service: an os-frameworks task that owns the radio's control
// link and its audio start (radio.h).
//
// The USB host task reports the radio's serial ports and audio as they come
// and go (vRadioSerialMounted() and the audio notification); each report
// becomes a message to this task, which does the bounded work in
// radio_link.c.  A timer every poll_period retries the start-up unkey when
// one is due and keeps the software TX limit.
//
// A report that cannot be queued (the queue is full, or the service is not
// running yet) is not lost: the service reconciles its ports and the audio
// with TinyUSB's devices on its next poll.
//
// It also provides the radio tuner (link/radio_tuner.hpp): the ALE station
// asks for each scan step and for the scan's end, and this task takes the
// station's steps (radio-control-full's ChannelControl: split, the parked TX
// VFO, the tuner, frequency and USB mode) over CI-V, so the control port keeps
// one owner.
//
// The radio's receive audio goes to the modem core through the Receiver
// below, its own task: every rx_period it moves what the USB audio ring
// holds into the receive path's shared ring (link/rx_shared.hpp), and starts
// a new segment there whenever audio was dropped or skipped (a transmission,
// an overrun, the audio restarting).
//
// And it transmits: keyed (ChannelControl::prepare_key, Radio::key), the
// samples streamed into the radio's USB audio ring every tx_period, and once
// the ring has drained, the checked unkey and the scan's receive arrangement
// back.  An abort or the radio's audio going cuts it short, still through
// the unkey. A failed unkey/restore retains the transmission and its samples
// across at most three attempts, spaced by 100 ms after each failure. If
// receive still cannot be confirmed, the required task faults; it does not
// release the caller's buffer or claim a completed transmission.
//
// Its handlers block on USB requests and CI-V exchanges, each bounded
// (usb_request.h, radio-control-full's IcomCiv).  The longest, a serial port's mount, makes up
// to three USB requests and a start-up unkey, so the service's silence budget
// is several seconds (config below), not the image service's 300 ms.
//
// Portable: os-frameworks and radio_link.c only.  The role that holds it
// gives it to its image's supervisor (roles/io/io.cpp).

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include <osfw/task.hpp>
#include <osfw/task_config.hpp>

namespace radio
{

struct Event
{
    enum class Kind : std::uint8_t
    {
        serial_mounted,   // index: TinyUSB CDC index
        serial_unmounted, // index: TinyUSB CDC index
        audio_mounted,    // index: USB device address
        audio_unmounted,
        tune,     // index unused; request, hertz and park_hz: the tuner's request
        end_scan, // index unused; request: the tuner's request
        transmit, // index unused; request, hertz, samples and count: the tuner's request
    };

    Kind kind;
    std::uint8_t index;
    std::uint32_t request = 0;
    std::uint32_t hertz = 0;
    std::uint32_t park_hz = 0;
    const std::int16_t* samples = nullptr;
    std::uint32_t count = 0;
};

inline constexpr std::size_t stack_bytes = 3072;
inline constexpr std::size_t queue_depth = 16;
inline constexpr osfw::Duration poll_period{100'000};
inline constexpr osfw::Duration tx_period{2'000}; // the audio ring holds 85 ms
inline constexpr osfw::Duration rx_period{5'000}; // the USB receive ring holds 341 ms

// The service's supervision, for a task ID the image gives it.
[[nodiscard]] constexpr osfw::TaskConfig config(const osfw::TaskId id) noexcept
{
    return {
        .id = id,
        .required = true,
        .priority = 2,
        .stack_bytes = stack_bytes,
        .queue_depth = queue_depth,
        .health_interval = {1'000'000},
        .max_silence = {8'000'000}, // a serial port's mount: up to three 1 s USB requests and an unkey
        .startup_budget = {2'000'000},
        .stop_budget = {1'000'000},
    };
}

class Service final : public osfw::AsyncTask<Event>
{
public:
    Service(osfw::ISupervisor& supervisor, osfw::TaskStorage<Event>& storage) noexcept;

    // Before the USB host starts: set up radio_link.c, take the USB host's
    // reports and attach the radio tuner.  One service per image.
    void attach() noexcept;

    // From the USB host task: never blocks.
    void post(Event event) noexcept;

private:
    osfw::Result<void> on_start(osfw::StartContext& context) noexcept override;
    osfw::Result<void> on_message(osfw::Message<Event> message, osfw::DispatchContext& context) noexcept override;
    osfw::Result<void> on_timeout(osfw::DispatchContext& context) noexcept override;
    osfw::Result<osfw::HealthCheckpoint> on_health(osfw::HealthContext& context) noexcept override;
    osfw::Result<void> on_ready(osfw::ReadySource source, osfw::DispatchContext& context) noexcept override;
    osfw::Result<void> on_stop(osfw::StopContext& context) noexcept override;

    void tune(std::uint32_t request, std::uint32_t hertz, std::uint32_t park_hz) noexcept;
    void end_scan(std::uint32_t request) noexcept;
    [[nodiscard]] osfw::Result<void> transmit(const Event& event) noexcept;
    [[nodiscard]] osfw::Result<void> send() noexcept; // feed, drain, or retry checked receive recovery
    [[nodiscard]] osfw::Result<void> finish_transmission(bool played, const char* why) noexcept;
    [[nodiscard]] osfw::Result<void> recover_receive() noexcept;
    [[nodiscard]] osfw::Result<void> schedule(osfw::DispatchContext& context) const noexcept;

    struct Transmission
    {
        std::uint32_t request = 0; // 0: none in progress
        std::uint32_t hertz = 0;
        const std::int16_t* samples = nullptr;
        std::uint32_t count = 0;
        std::uint32_t sent = 0;
        std::uint32_t capacity = 0;  // the audio ring, empty
        std::uint32_t underruns = 0; // the audio's count when it started
        std::uint32_t started_ms = 0;
        std::uint32_t deadline_ms = 0; // the samples' length and a margin
        std::uint32_t drained_ms = 0;  // 0: the ring has not drained yet
        std::uint32_t recover_due_ms = 0;
        std::uint8_t recover_attempts = 0;
        bool recovering = false; // no more samples may be submitted
        bool played = false;     // retained outcome, published only after checked recovery
    };

    Transmission mTx{};
    std::uint32_t mLinkPollDueMs = 0;                         // the link's own poll keeps poll_period
    static constexpr std::uint32_t audio_report_ms = 10'000U; // the audio streams' counters on the console
    std::uint32_t mAudioReportDueMs = audio_report_ms;
    std::atomic<bool> mResyncPending{false};
};

// The receive forwarder: every rx_period it moves what the USB audio ring
// holds into the receive path's shared ring (link/rx_shared.hpp).  Its own
// task, above the radio service, so the service's blocking CI-V/CAT
// exchanges (a tune, a scan's preparation at 4800 baud) never stall the
// audio: before, a CAT exchange longer than the USB ring (341 ms) dropped
// receive audio (measured on the SK-AM64 with an FT-817, 2026-12-13).  It
// is the USB ring's only reader and the shared ring's only writer; from the
// radio service it needs only whether a transmission is under way.
inline constexpr std::size_t receiver_stack_bytes = 2048; // a pass: a 256-byte block and the rings' reads (the DK1's SRAM1 is full)
inline constexpr std::size_t receiver_queue_depth = 1;

struct ReceiverCommand
{
    std::uint8_t unused;
};

[[nodiscard]] constexpr osfw::TaskConfig receiver_config(const osfw::TaskId id) noexcept
{
    return {
        .id = id,
        .required = true,
        .priority = 4, // above the radio service (2), below the USB host stack
        .stack_bytes = receiver_stack_bytes,
        .queue_depth = receiver_queue_depth,
        .health_interval = {100'000},
        .max_silence = {300'000}, // it never blocks: a pass is bounded by the rings
        .startup_budget = {2'000'000},
        .stop_budget = {1'000'000},
    };
}

class Receiver final : public osfw::AsyncTask<ReceiverCommand>
{
public:
    Receiver(osfw::ISupervisor& supervisor, osfw::TaskStorage<ReceiverCommand>& storage) noexcept;

private:
    osfw::Result<void> on_start(osfw::StartContext& context) noexcept override;
    osfw::Result<void> on_message(osfw::Message<ReceiverCommand> message, osfw::DispatchContext& context) noexcept override;
    osfw::Result<void> on_timeout(osfw::DispatchContext& context) noexcept override;
    osfw::Result<osfw::HealthCheckpoint> on_health(osfw::HealthContext& context) noexcept override;
    osfw::Result<void> on_ready(osfw::ReadySource source, osfw::DispatchContext& context) noexcept override;
    osfw::Result<void> on_stop(osfw::StopContext& context) noexcept override;

    void forward() noexcept; // one rx_period of receive audio to the modem core
    bool mGap = true;        // the next forwarded sample starts a new segment
};

} // namespace radio
