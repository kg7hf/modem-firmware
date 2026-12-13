// Copyright (C) 2026 Paul R. Decker. SPDX-License-Identifier: GPL-3.0-or-later
// Run the production service through the real TaskCore and BasicWatchdog.
// A deterministic storage port supplies one dispatch turn; no board or radio.
#include "link/radio_tuner.hpp"
#include "link/rx_shared.hpp"
#include "radio_civ.hpp"
#include "radio_service.hpp"
#include "task.h"
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <optional>
extern "C"
{
#include "link/tx_render.h"
#include "radio_civ.h"
#include "radio_host_port.h"
#include "radio_link.h"
#include "radio_select_service.h"
#include "usb_audio_host.h"
}

// Test-only feeder port: the real FreeRTOS feeder runs indefinitely. This
// deterministic port uses the same friend seam to call the actual supervisor
// claim and feed paths; it supplies no replacement supervision policy.
namespace osfw::freertos
{
template <std::size_t> class WatchdogTask
{
public:
    explicit WatchdogTask(BasicWatchdog& supervisor) noexcept : mSupervisor{supervisor} {}
    Result<void> start(Duration max_cycle) noexcept
    {
        osfw::detail::Lock lock{mSupervisor.gate()};
        return mSupervisor.claim_feeder_locked(max_cycle);
    }
    void cycle() noexcept { mSupervisor.feed_cycle(); }

private:
    BasicWatchdog& mSupervisor;
};
} // namespace osfw::freertos

namespace
{
struct Ports
{
    std::uint32_t now{};
    unsigned keys{}, unkeys{}, writes{}, tunes{};
    unsigned failures{};
    bool key_fails{}, restore_fails{}, audio{true};
    RadioState_t state{eRadioStateReceive};
} ports;

class Storage final : public osfw::TaskStorage<radio::Event>
{
public:
    explicit Storage(const osfw::TaskConfig& config) : mConfig{config} {}
    void turn()
    {
        REQUIRE(mTurn);
        mTurn(mService);
    }
    bool parked{};

private:
    const osfw::TaskConfig* configuration() const noexcept override { return &mConfig; }
    bool launch(void (*turn)(void*), void* value) noexcept override
    {
        mTurn = turn;
        mService = value;
        return true;
    }
    bool push(const void* value) noexcept override
    {
        if (mMessage)
            return false;
        mMessage = *static_cast<const radio::Event*>(value);
        return true;
    }
    bool pop(void* value) noexcept override
    {
        if (!mMessage)
            return false;
        std::memcpy(value, &*mMessage, sizeof(radio::Event));
        mMessage.reset();
        return true;
    }
    void discard() noexcept override { mMessage.reset(); }
    void wake() noexcept override {}
    bool wake_from_isr() noexcept override { return false; }
    void wait(osfw::Duration) noexcept override {}
    void publish_park() noexcept override { parked = true; }
    void wait_park(osfw::Duration) noexcept override { FAIL("unexpected blocking park wait"); }
    bool is_worker() const noexcept override { return false; }
    const osfw::TaskConfig& mConfig;
    void (*mTurn)(void*){};
    void* mService{};
    std::optional<radio::Event> mMessage;
};

struct Board final : osfw::Board, osfw::Gate
{
    bool locked{};
    unsigned logs{}, feeds{};
    std::optional<osfw::CriticalFault> fault;
    void enter() noexcept override
    {
        REQUIRE_FALSE(locked);
        locked = true;
    }
    void leave() noexcept override
    {
        REQUIRE(locked);
        locked = false;
    }
    osfw::MonotonicTime now() noexcept override { return {static_cast<std::uint64_t>(ports.now) * 1000U}; }
    bool watchdog_armed() noexcept override { return true; }
    osfw::FeedWindow feed_if_window_open(osfw::MonotonicTime) noexcept override
    {
        REQUIRE(locked);
        ++feeds;
        return osfw::FeedWindow::fed;
    }
    void record_critical(const osfw::CriticalFault& value) noexcept override
    {
        REQUIRE(locked);
        fault = value;
        ++logs;
    }
};

struct Fixture
{
    osfw::TaskConfig config{radio::config({1})};
    Board board;
    osfw::TaskRecord record;
    osfw::BasicWatchdog supervisor{board, board};
    osfw::freertos::WatchdogTask<1> feeder{supervisor};
    Storage storage{config};
    radio::Service service{supervisor, storage};
    std::array<std::int16_t, 48> samples{};
    const radio_tuner::Tuner* tuner{};
    Fixture()
    {
        ports = {};
        REQUIRE(supervisor.prepare({&config, 1}, {&record, 1}, *osfw::Deadline::after({0}, {2'000'000})));
        REQUIRE(service.register_task(true));
        service.attach();
        tuner = radio_tuner::attached();
        REQUIRE(tuner);
        REQUIRE(service.start());
        storage.turn();
        REQUIRE(service.state() == osfw::TaskState::running);
    }
    void tick(std::uint32_t ms)
    {
        ports.now = ms;
        storage.turn();
    }
    void transmit()
    {
        REQUIRE(tuner->transmit(7, 7'102'000, samples.data(), static_cast<std::uint32_t>(samples.size())));
        storage.turn();
    }
    void drained()
    {
        tick(2);
        tick(28);
    }
    void still_owned()
    {
        CHECK(tuner->result().request != 7);
        CHECK_FALSE(tuner->ready());
        CHECK_FALSE(tuner->can_transmit());
        CHECK_FALSE(tuner->transmit(8, 7'102'000, samples.data(), static_cast<std::uint32_t>(samples.size())));
        CHECK_FALSE(tuner->tune(9, 14'109'000, 0));
        CHECK_FALSE(tuner->end_scan(10));
        CHECK(ports.keys == 1);
        CHECK(ports.tunes == 0);
    }
};
} // namespace

TickType_t xTaskGetTickCount() noexcept
{
    return ports.now;
}
namespace radio::civ
{
radio_control::Status tune(std::uint32_t, std::uint32_t) noexcept
{
    ++ports.tunes;
    return {};
}
radio_control::Status end_scan() noexcept
{
    return {};
}
radio_control::Status key(std::uint32_t) noexcept
{
    ++ports.keys;
    ports.state = eRadioStateTransmitting;
    return ports.key_fails ? radio_control::Status{radio_control::StatusCode::timeout, "key reply lost"} : radio_control::Status{};
}
radio_control::Status end_transmission() noexcept
{
    ++ports.unkeys;
    if (ports.unkeys <= ports.failures)
    {
        if (ports.restore_fails)
            ports.state = eRadioStateReceive;
        return {radio_control::StatusCode::timeout, "receive restoration not confirmed"};
    }
    ports.state = eRadioStateReceive;
    return {};
}
} // namespace radio::civ
namespace rx_shared
{
Region* region() noexcept
{
    return nullptr;
}
AudioSamples* samples() noexcept
{
    return nullptr;
}
} // namespace rx_shared
extern "C"
{
    void vRadioHostLog(const char*, ...) {}
    void vRadioLinkInit() {}
    void vRadioLinkSerialMounted(std::uint8_t) {}
    void vRadioLinkSerialUnmounted(std::uint8_t) {}
    void vRadioLinkAudioMounted(std::uint8_t) {}
    void vRadioLinkAudioUnmounted() {}
    void vRadioLinkPoll() {}
    void vRadioLinkReconcile() {}
    void vRadioSelectAttach() {}
    void vUsbAudioSetNotify(UsbAudioNotify_t) {}
    void vUsbAudioLogStats() {}
    bool xUsbAudioCanTransmit()
    {
        return ports.audio;
    }
    RadioState_t xRadioCivState()
    {
        return ports.state;
    }
    TxRenderMailbox_t* pxTxRenderMailbox()
    {
        return nullptr;
    }
    RadioAudio_t xUsbAudioGetRadioAudio()
    {
        static const RadioAudioOps_t ops{"fake",
                                         [](void*) { return ports.audio; },
                                         [](void*) { return std::uint32_t{48'000}; },
                                         [](void*, std::int16_t*, std::uint32_t) { return std::uint32_t{0}; },
                                         [](void*) { return false; },
                                         [](void*, const std::int16_t*, std::uint32_t count)
                                         {
                                             ++ports.writes;
                                             return count;
                                         },
                                         [](void*) { return std::uint32_t{4096}; },
                                         [](void*, RadioAudioStats_t* stats) { *stats = {}; }};
        return {&ops, nullptr};
    }
}

TEST_CASE("Failed unkey retains transmission until a spaced retry restores receive")
{
    Fixture f;
    ports.failures = 2;
    ports.restore_fails = true;
    f.transmit();
    f.drained();
    REQUIRE(ports.unkeys == 1);
    f.still_owned();
    f.tick(126);
    CHECK(ports.unkeys == 1);
    f.tick(128);
    REQUIRE(ports.unkeys == 2);
    f.still_owned();
    f.tick(226);
    CHECK(ports.unkeys == 2);
    f.tick(228);
    REQUIRE(ports.unkeys == 3);
    CHECK(f.tuner->result().request == 7);
    CHECK(f.tuner->result().ok);
    CHECK(f.tuner->ready());
    CHECK(f.tuner->can_transmit());
    CHECK(ports.writes == 1);
    CHECK_FALSE(f.supervisor.task_fault(f.config.id));
}

TEST_CASE("Exhausted unkey recovery faults the required task without completing its transmission")
{
    Fixture f;
    REQUIRE(f.feeder.start({500'000}));
    f.feeder.cycle();
    REQUIRE(f.board.feeds == 1);
    ports.failures = 99;
    f.transmit();
    f.drained();
    f.tick(128);
    f.feeder.cycle();
    REQUIRE(f.board.feeds == 2); // bounded recovery is still healthy
    f.tick(228);
    f.feeder.cycle();
    CHECK(f.board.feeds == 2);              // required-task fault prevents the actual feed
    CHECK_FALSE(f.supervisor.boot_fault()); // the feeder did not miss its own window
    CHECK(ports.unkeys == 3);
    f.still_owned();
    CHECK(ports.writes == 1);
    REQUIRE(f.service.state() == osfw::TaskState::faulted);
    const auto fault = f.supervisor.task_fault(f.config.id);
    REQUIRE(fault);
    CHECK(fault->reason == osfw::Error::effect_unknown);
    REQUIRE(f.board.fault);
    CHECK(f.board.fault->task->value == f.config.id.value);
    CHECK(f.board.logs == 1);
    f.tick(1000);
    CHECK(ports.unkeys == 3);
    CHECK(f.tuner->result().request != 7);
}

TEST_CASE("A failed key keeps its buffer until checked receive recovery succeeds")
{
    Fixture f;
    ports.key_fails = true;
    ports.failures = 1;
    f.transmit();
    REQUIRE(ports.unkeys == 1);
    f.still_owned();
    CHECK(ports.writes == 0);
    f.tick(98);
    CHECK(ports.unkeys == 1);
    f.tick(100);
    CHECK(ports.unkeys == 2);
    CHECK(f.tuner->result().request == 7);
    CHECK_FALSE(f.tuner->result().ok);
    CHECK(f.tuner->ready());
    CHECK(ports.writes == 0);
}

TEST_CASE("An abort remains failed after successful unkey retry and sends no further samples")
{
    Fixture f;
    ports.failures = 1;
    f.transmit();
    f.tuner->abort_transmit();
    f.tick(2);
    REQUIRE(ports.unkeys == 1);
    f.still_owned();
    f.tick(102);
    CHECK(ports.unkeys == 2);
    CHECK(f.tuner->result().request == 7);
    CHECK_FALSE(f.tuner->result().ok);
    CHECK(ports.writes == 1);
}

TEST_CASE("A refused competing transmission cannot clear a pending abort")
{
    Fixture f;
    f.transmit();
    f.tuner->abort_transmit();
    REQUIRE_FALSE(f.tuner->transmit(8, 7'102'000, f.samples.data(), static_cast<std::uint32_t>(f.samples.size())));
    f.tick(2);
    CHECK(ports.keys == 1);
    CHECK(ports.unkeys == 1);
    CHECK(ports.writes == 1);
    CHECK(f.tuner->result().request == 7);
    CHECK_FALSE(f.tuner->result().ok);
    CHECK(f.tuner->ready());
}

TEST_CASE("Clean receive recovery preserves the normal completion and next scan step")
{
    Fixture f;
    f.transmit();
    f.drained();
    REQUIRE(ports.unkeys == 1);
    CHECK(f.tuner->result().request == 7);
    CHECK(f.tuner->result().ok);
    CHECK(f.tuner->ready());
    CHECK(f.tuner->can_transmit());
    REQUIRE(f.tuner->tune(8, 14'109'000, 0));
    f.storage.turn();
    CHECK(ports.tunes == 1);
    CHECK(f.tuner->result().request == 8);
}

TEST_CASE("Stopping the required service cannot claim quiescence after unconfirmed unkey")
{
    Fixture f;
    ports.failures = 99;
    f.transmit();
    REQUIRE(f.supervisor.permit_planned_stop(f.config.id));
    REQUIRE(f.service.stop(osfw::StopMode::request, *osfw::Deadline::after(f.board.now(), {1'000'000})));
    f.storage.turn();
    REQUIRE(f.service.state() == osfw::TaskState::faulted);
    REQUIRE(f.supervisor.task_fault(f.config.id));
    CHECK(f.supervisor.task_fault(f.config.id)->reason == osfw::Error::effect_unknown);
    CHECK(ports.unkeys == 1);
    f.still_owned();
}
