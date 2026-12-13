/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The radio service (radio_service.hpp).

#include "radio_service.hpp"

#include <osfw/time.hpp>

#include "FreeRTOS.h"
#include "task.h"

#include "link/radio_tuner.hpp"
#include "link/rx_shared.hpp"

#include "radio_civ.hpp"

extern "C"
{
#include "link/tx_render.h"
#include "radio.h"
#include "radio_civ.h"
#include "radio_host_port.h"
#include "radio_link.h"
#include "radio_select_service.h"
#include "usb_audio_host.h"
}

namespace radio
{

namespace
{

// The one service, for the USB host's C callbacks.
Service* attached = nullptr;

void audio_notify(const std::uint8_t daddr, const bool mounted) noexcept
{
    if (attached != nullptr)
    {
        attached->post({mounted ? Event::Kind::audio_mounted : Event::Kind::audio_unmounted, daddr});
    }
}

// The radio tuner (link/radio_tuner.hpp).  The last result is published
// with its request number written last, so a reader that sees the number
// sees the rest.
std::atomic<std::uint32_t> tune_ok{0};
std::atomic<std::uint32_t> tune_hertz{0};
std::atomic<std::uint32_t> tune_done{0};
// The worker owns the transmission through checked unkey and restoration.
// Other tasks must not interpret a partial recovery as a ready radio.
std::atomic<bool> transmission_owned{false};

bool tuner_ready() noexcept
{
    return !transmission_owned.load(std::memory_order_acquire) && xRadioCivState() == eRadioStateReceive;
}

bool tuner_request(const Event& event) noexcept
{
    return attached != nullptr && event.request != 0U && !transmission_owned.load(std::memory_order_acquire) && attached->message_queue().try_copy(event).has_value();
}

bool tuner_tune(const std::uint32_t request, const std::uint32_t hertz, const std::uint32_t park_hz) noexcept
{
    Event event{Event::Kind::tune, 0};
    event.request = request;
    event.hertz = hertz;
    event.park_hz = park_hz;
    return tuner_request(event);
}

bool tuner_end_scan(const std::uint32_t request) noexcept
{
    Event event{Event::Kind::end_scan, 0};
    event.request = request;
    return tuner_request(event);
}

std::atomic<bool> abort_requested{false};

bool tuner_transmit(const std::uint32_t request, const std::uint32_t hertz, const std::int16_t* const samples, const std::uint32_t count) noexcept
{
    if (transmission_owned.load(std::memory_order_acquire))
    {
        return false; // a refused new request must not clear the current abort
    }

    Event event{Event::Kind::transmit, 0};
    event.request = request;
    event.hertz = hertz;
    event.samples = samples;
    event.count = count;
    abort_requested.store(false, std::memory_order_relaxed);
    return tuner_request(event);
}

void tuner_abort_transmit() noexcept
{
    abort_requested.store(true, std::memory_order_relaxed);
}

bool tuner_can_transmit() noexcept
{
    return !transmission_owned.load(std::memory_order_acquire) && xUsbAudioCanTransmit();
}

std::uint32_t now_ms() noexcept
{
    return static_cast<std::uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

// After the last sample leaves the ring, the host controller may still hold
// a few frames already scheduled: they play before the unkey.
constexpr std::uint32_t drain_margin_ms = 25U;
constexpr std::uint32_t transmit_margin_ms = 3'000U;
constexpr std::uint32_t recover_delay_ms = 100U;
constexpr std::uint8_t recover_attempt_limit = 3U;

void publish_result(const std::uint32_t request, const bool ok, const std::uint32_t hertz) noexcept
{
    tune_ok.store(ok ? 1U : 0U, std::memory_order_relaxed);
    tune_hertz.store(hertz, std::memory_order_relaxed);
    tune_done.store(request, std::memory_order_release);
}

radio_tuner::Result tuner_result() noexcept
{
    const std::uint32_t request = tune_done.load(std::memory_order_acquire);
    return {request, tune_ok.load(std::memory_order_relaxed) != 0U, tune_hertz.load(std::memory_order_relaxed)};
}

constexpr radio_tuner::Tuner tuner{tuner_ready, tuner_tune, tuner_end_scan, tuner_transmit, tuner_abort_transmit, tuner_can_transmit, tuner_result};

[[nodiscard]] osfw::Result<void> schedule_poll(osfw::DispatchContext& context) noexcept
{
    const auto wake = osfw::Deadline::after(context.now(), poll_period);

    if (!wake)
    {
        return std::unexpected(wake.error());
    }

    return context.schedule_timeout(*wake);
}

} // namespace

Service::Service(osfw::ISupervisor& supervisor, osfw::TaskStorage<Event>& storage) noexcept : AsyncTask{supervisor, storage} {}

void Service::attach() noexcept
{
    vRadioLinkInit();
    attached = this;
    vUsbAudioSetNotify(audio_notify);
    radio_tuner::attach(tuner);
    vRadioSelectAttach();
}

// One scan step: the scan prepared when it starts (or its park changes),
// then the frequency and USB on VFO A, each read back (radio_civ.hpp).
void Service::tune(const std::uint32_t request, const std::uint32_t hertz, const std::uint32_t park_hz) noexcept
{
    if (mTx.request != 0U)
    {
        publish_result(request, false, 0U);
        return;
    }

    const radio_control::Status status = civ::tune(hertz, park_hz);

    if (!status.is_ok())
    {
        vRadioHostLog("radio: tune to %u Hz (park %u Hz) failed: %s\r\n", static_cast<unsigned>(hertz), static_cast<unsigned>(park_hz), status.message);
    }

    publish_result(request, status.is_ok(), hertz);
}

// The scan stopped: split off and the tuner out (radio_civ.hpp).
void Service::end_scan(const std::uint32_t request) noexcept
{
    if (mTx.request != 0U)
    {
        publish_result(request, false, 0U);
        return;
    }

    const radio_control::Status status = civ::end_scan();

    if (!status.is_ok())
    {
        vRadioHostLog("radio: ending the scan failed: %s\r\n", status.message);
    }

    publish_result(request, status.is_ok(), 0U);
}

// Key, then stream from the next tx_period (send()).
osfw::Result<void> Service::transmit(const Event& event) noexcept
{
    if (mTx.request != 0U || event.samples == nullptr || event.count == 0U)
    {
        publish_result(event.request, false, 0U);
        return {};
    }

    if (!xUsbAudioCanTransmit())
    {
        vRadioHostLog("radio: transmission refused: the radio's audio OUT is not running\r\n");
        publish_result(event.request, false, 0U);
        return {};
    }

    const RadioAudio_t audio = xUsbAudioGetRadioAudio();
    RadioAudioStats_t stats{};
    audio.pxOps->pxGetStats(audio.pvAudio, &stats);
    const std::uint32_t start = now_ms();
    // Install ownership before a key attempt: a missing reply can leave TX on.
    mTx = {.request = event.request,
           .hertz = event.hertz,
           .samples = event.samples,
           .count = event.count,
           .sent = 0U,
           .capacity = audio.pxOps->pxTransmitSpace(audio.pvAudio),
           .underruns = stats.ulTransmitUnderruns,
           .started_ms = start,
           .deadline_ms = start + (event.count / 48U) + transmit_margin_ms,
           .drained_ms = 0U};
    transmission_owned.store(true, std::memory_order_release);
    const radio_control::Status keyed = civ::key(event.hertz);

    if (!keyed.is_ok())
    {
        vRadioHostLog("radio: key on %u Hz failed: %s\r\n", static_cast<unsigned>(event.hertz), keyed.message);
        return finish_transmission(false, "key was not confirmed");
    }

    // Keep the existing playback budget: it starts after successful keying.
    mTx.started_ms = now_ms();
    mTx.deadline_ms = mTx.started_ms + (event.count / 48U) + transmit_margin_ms;
    vRadioHostLog("radio: keyed on %u Hz, sending %u samples (%u ms)\r\n", static_cast<unsigned>(event.hertz), static_cast<unsigned>(event.count), static_cast<unsigned>(event.count / 48U));
    return send();
}

osfw::Result<void> Service::send() noexcept
{
    if (mTx.recovering)
    {
        return recover_receive();
    }

    if (abort_requested.load(std::memory_order_relaxed))
    {
        return finish_transmission(false, "aborted");
    }

    if (!xUsbAudioCanTransmit())
    {
        return finish_transmission(false, "the radio's audio went");
    }

    const std::uint32_t now = now_ms();

    if (static_cast<std::int32_t>(now - mTx.deadline_ms) > 0)
    {
        return finish_transmission(false, "the samples did not play in time");
    }

    const RadioAudio_t audio = xUsbAudioGetRadioAudio();

    if (mTx.sent < mTx.count)
    {
        mTx.sent += audio.pxOps->pxWriteTransmit(audio.pvAudio, mTx.samples + mTx.sent, mTx.count - mTx.sent);
        return {};
    }

    if (mTx.drained_ms == 0U)
    {
        if (audio.pxOps->pxTransmitSpace(audio.pvAudio) >= mTx.capacity)
        {
            mTx.drained_ms = now;
        }

        return {};
    }

    if (now - mTx.drained_ms >= drain_margin_ms)
    {
        return finish_transmission(true, nullptr);
    }
    return {};
}

// Stop sending first; the completion and sample lease wait for checked RX.
osfw::Result<void> Service::finish_transmission(const bool played, const char* const why) noexcept
{
    if (!mTx.recovering)
    {
        mTx.recovering = true;
        mTx.played = played;
        mTx.recover_due_ms = now_ms();
        if (played)
        {
            const RadioAudio_t audio = xUsbAudioGetRadioAudio();
            RadioAudioStats_t stats{};
            audio.pxOps->pxGetStats(audio.pvAudio, &stats);
            vRadioHostLog("radio: sent %u samples in %u ms (%u underruns); restoring receive\r\n", static_cast<unsigned>(mTx.count), static_cast<unsigned>(now_ms() - mTx.started_ms),
                          static_cast<unsigned>(stats.ulTransmitUnderruns - mTx.underruns));
        }
        else
        {
            vRadioHostLog("radio: transmission stopped after %u of %u samples (%s); restoring receive\r\n", static_cast<unsigned>(mTx.sent), static_cast<unsigned>(mTx.count), why);
        }
    }
    return recover_receive();
}

osfw::Result<void> Service::recover_receive() noexcept
{
    if (mTx.recover_attempts >= recover_attempt_limit)
    {
        return std::unexpected(osfw::Error::effect_unknown);
    }
    if (static_cast<std::int32_t>(now_ms() - mTx.recover_due_ms) < 0)
    {
        return {};
    }

    ++mTx.recover_attempts;
    const radio_control::Status ended = civ::end_transmission();
    if (!ended.is_ok())
    {
        vRadioHostLog("radio: receive recovery attempt %u failed: %s\r\n", static_cast<unsigned>(mTx.recover_attempts), ended.message);
        mTx.recover_due_ms = now_ms() + recover_delay_ms;
        // Retain mTx and the caller's samples. The required task fault inhibits
        // the image supervisor's watchdog feeds; it is not an unkey confirmation.
        return mTx.recover_attempts == recover_attempt_limit ? osfw::Result<void>{std::unexpected(osfw::Error::effect_unknown)} : osfw::Result<void>{};
    }

    const std::uint32_t request = mTx.request;
    const bool played = mTx.played;
    mTx = {};
    // Publish readiness before completion. The station acquire-reads tune_done
    // before checking ready(), so it cannot observe this result with the old
    // ownership flag. A newly admitted command waits for this worker to return.
    transmission_owned.store(false, std::memory_order_release);
    publish_result(request, played, 0U);
    vRadioHostLog("radio: receive restored\r\n");
    return {};
}

// Receive audio to the shared ring (link/rx_shared.hpp).  Nothing is
// forwarded before A7-0's receiver runs, while it renders a transmission
// (a render request outstanding in the mailbox), or while transmitting: the
// station is simplex, so that audio is skipped, not dropped.  Whatever is
// skipped or dropped makes the next forwarded sample start a new segment.
void Receiver::forward() noexcept
{
    rx_shared::Region* const shared = rx_shared::region();
    rx_shared::AudioSamples* const samples = rx_shared::samples();
    const RadioAudio_t audio = xUsbAudioGetRadioAudio();
    std::array<std::int16_t, 128> block{}; // a pass loops until the USB ring is empty

    if (shared == nullptr || samples == nullptr || !audio.pxOps->pxIsRunning(audio.pvAudio))
    {
        mGap = true;
        return;
    }

    const TxRenderMailbox_t* const render = pxTxRenderMailbox();
    const bool rendering = (render != nullptr) && (render->request != render->done);
    // The radio service owns a transmission until its checked unkey and
    // receive restoration (transmission_owned): the station is simplex.
    const bool forwarding = (shared->magic == rx_shared::magic) && !transmission_owned.load(std::memory_order_acquire) && !rendering;
    rx_shared::AudioRing& ring = shared->audio;

    for (;;)
    {
        // A read stops at a hole in the USB ring (samples it dropped because
        // this task fell behind): the samples after it
        // start a new segment.  At the hole a read returns nothing until the
        // hole is taken, so it is taken before every read.
        if (audio.pxOps->pxReceiveHole(audio.pvAudio))
        {
            mGap = true;
        }

        const std::uint32_t count = audio.pxOps->pxReadReceive(audio.pvAudio, block.data(), static_cast<std::uint32_t>(block.size()));

        if (count == 0U)
        {
            return;
        }

        if (!forwarding)
        {
            mGap = true;
            continue;
        }

        const std::uint32_t head = ring.head;
        const std::uint32_t space = static_cast<std::uint32_t>(rx_shared::audio_samples) - (head - ring.tail);
        const std::uint32_t taken = (count < space) ? count : space;

        if (taken == 0U) // A7-0 is busy (rendering): one gap when it catches up, not one per pass
        {
            ring.dropped_samples = ring.dropped_samples + count;
            mGap = true;
            continue;
        }

        if (mGap || ring.segment == 0U)
        {
            ring.segment_head = head;
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            ring.gap_events = ring.gap_events + ((ring.segment == 0U) ? 0U : 1U);
            ring.segment = ring.segment + 1U;
            mGap = false;
        }

        for (std::uint32_t i = 0; i < taken; ++i)
        {
            (*samples)[(head + i) & (rx_shared::audio_samples - 1U)] = block[i];
        }

        __atomic_thread_fence(__ATOMIC_SEQ_CST); // the samples before the head
        ring.head = head + taken;

        if (taken < count)
        {
            ring.dropped_samples = ring.dropped_samples + (count - taken);
            mGap = true;
        }
    }
}

// The next wake: every tx_period while transmitting, else poll_period (the
// receive audio is the Receiver's).
osfw::Result<void> Service::schedule(osfw::DispatchContext& context) const noexcept
{
    const auto wake = osfw::Deadline::after(context.now(), (mTx.request != 0U) ? tx_period : poll_period);

    if (!wake)
    {
        return std::unexpected(wake.error());
    }

    return context.schedule_timeout(*wake);
}

void Service::post(const Event event) noexcept
{
    if (!message_queue().try_copy(event))
    {
        mResyncPending.store(true, std::memory_order_relaxed);
    }
}

osfw::Result<void> Service::on_start(osfw::StartContext& context) noexcept
{
    if (const auto ready = context.report_ready(); !ready)
    {
        return ready;
    }

    vRadioHostLog("radio: service running, waiting for a radio\r\n");
    return schedule_poll(context);
}

osfw::Result<void> Service::on_message(const osfw::Message<Event> message, osfw::DispatchContext& context) noexcept
{
    const Event& event = message.value;

    switch (event.kind)
    {
    case Event::Kind::serial_mounted:
        vRadioLinkSerialMounted(event.index);
        break;
    case Event::Kind::serial_unmounted:
        vRadioLinkSerialUnmounted(event.index);
        break;
    case Event::Kind::audio_mounted:
        vRadioLinkAudioMounted(event.index);
        break;
    case Event::Kind::audio_unmounted:
        vRadioLinkAudioUnmounted();
        break;
    case Event::Kind::tune:
        tune(event.request, event.hertz, event.park_hz);
        break;
    case Event::Kind::end_scan:
        end_scan(event.request);
        break;
    case Event::Kind::transmit:
        if (const auto sent = transmit(event); !sent)
        {
            return sent;
        }
        return schedule(context); // tx_period while it runs
    }

    return {};
}

osfw::Result<void> Service::on_timeout(osfw::DispatchContext& context) noexcept
{
    if (mTx.request != 0U)
    {
        if (const auto sent = send(); !sent) // reconnection waits for checked cleanup
        {
            return sent;
        }
        return schedule(context); // the Receiver drains what the radio sends meanwhile
    }

    // The link's reconciliation and poll keep their own poll_period.
    const std::uint32_t now = now_ms();

    if (static_cast<std::int32_t>(now - mLinkPollDueMs) >= 0)
    {
        mLinkPollDueMs = now + static_cast<std::uint32_t>(poll_period.microseconds / 1000U);

        if (mResyncPending.exchange(false, std::memory_order_relaxed))
        {
            vRadioLinkReconcile();
        }

        vRadioLinkPoll();
    }

    if (static_cast<std::int32_t>(now - mAudioReportDueMs) >= 0)
    {
        mAudioReportDueMs = now + audio_report_ms;
        vUsbAudioLogStats();
    }

    return schedule(context);
}

osfw::Result<osfw::HealthCheckpoint> Service::on_health(osfw::HealthContext& /*context*/) noexcept
{
    return osfw::HealthCheckpoint{}; // available: every handler returns within its bound
}

osfw::Result<void> Service::on_ready(osfw::ReadySource /*source*/, osfw::DispatchContext& /*context*/) noexcept
{
    return {};
}

osfw::Result<void> Service::on_stop(osfw::StopContext& context) noexcept
{
    if (mTx.request != 0U)
    {
        const auto ended = finish_transmission(false, "service stopping");
        if (!ended)
        {
            return ended;
        }
        if (mTx.request != 0U)
        {
            // Stop has no running timeout pump. Never park as quiescent while
            // radio state is uncertain; the existing required-task fault is safe.
            return std::unexpected(osfw::Error::effect_unknown);
        }
    }
    return context.report_quiescent();
}

// The Receiver (radio_service.hpp): forward() every rx_period, nothing else.

Receiver::Receiver(osfw::ISupervisor& supervisor, osfw::TaskStorage<ReceiverCommand>& storage) noexcept : AsyncTask{supervisor, storage} {}

namespace
{

[[nodiscard]] osfw::Result<void> schedule_receive(osfw::DispatchContext& context) noexcept
{
    const auto wake = osfw::Deadline::after(context.now(), rx_period);

    if (!wake)
    {
        return std::unexpected(wake.error());
    }

    return context.schedule_timeout(*wake);
}

} // namespace

osfw::Result<void> Receiver::on_start(osfw::StartContext& context) noexcept
{
    if (const auto ready = context.report_ready(); !ready)
    {
        return ready;
    }

    return schedule_receive(context);
}

osfw::Result<void> Receiver::on_message(osfw::Message<ReceiverCommand> /*message*/, osfw::DispatchContext& /*context*/) noexcept
{
    return {};
}

osfw::Result<void> Receiver::on_timeout(osfw::DispatchContext& context) noexcept
{
    forward();
    return schedule_receive(context);
}

osfw::Result<osfw::HealthCheckpoint> Receiver::on_health(osfw::HealthContext& /*context*/) noexcept
{
    return osfw::HealthCheckpoint{}; // a pass never blocks
}

osfw::Result<void> Receiver::on_ready(osfw::ReadySource /*source*/, osfw::DispatchContext& /*context*/) noexcept
{
    return {};
}

osfw::Result<void> Receiver::on_stop(osfw::StopContext& context) noexcept
{
    return context.report_quiescent();
}

} // namespace radio

// The USB host's serial-port reports (radio.h), from usb_host_events.c.

extern "C" void vRadioSerialMounted(const std::uint8_t ucIndex)
{
    if (radio::attached != nullptr)
    {
        radio::attached->post({radio::Event::Kind::serial_mounted, ucIndex});
    }
}

extern "C" void vRadioSerialUnmounted(const std::uint8_t ucIndex)
{
    if (radio::attached != nullptr)
    {
        radio::attached->post({radio::Event::Kind::serial_unmounted, ucIndex});
    }
}
