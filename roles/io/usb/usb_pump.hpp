/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// A supervised os-frameworks service that runs one TinyUSB stack (device or
// host).
//
// TinyUSB's own loop (tud_task(), tuh_task()) waits on its event queue and
// never returns, so a supervisor could never ask it for its health.  This
// service runs the stack in slices instead: each dispatch calls the stack's
// bounded task function (tud_task_ext(), tuh_task_ext()), which handles the
// queued events and returns once the queue has been idle for slice_ms or
// after CFG_TU?_TASK_EVENTS_PER_RUN events (tusb_config.h).  The service
// then signals itself ready and is dispatched again at once, so a USB event
// is still handled as soon as it is queued; between slices the framework
// checks its health.  A stack that hangs inside an event stops answering, and
// the image stops feeding its watchdog.
//
// on_start brings the stack up (Stack::start()).  A stack that is not ready to
// start yet (ready_later) is tried again every retry_ms, within the start-up
// budget: the task sleeps for retry_ms and signals itself start-up ready (a
// timer cannot be scheduled before the task runs).

#pragma once

#include <cstdint>

#include "FreeRTOS.h"
#include "task.h"

#include <osfw/task.hpp>
#include <osfw/task_config.hpp>
#include <osfw/time.hpp>

namespace io::usb
{

// A USB service takes no commands; its queue holds this placeholder.
struct NoCommand
{
    std::uint8_t unused;
};

inline constexpr std::size_t pump_stack_bytes = 4096;
inline constexpr std::size_t pump_queue_depth = 1;
inline constexpr std::uint32_t slice_ms = 20;
inline constexpr std::uint32_t retry_ms = 10;

// Supervision for a USB stack service at FreeRTOS priority, for a task ID
// the image gives it.  An idle slice ends after 20 ms; a busy one handles at
// most 16 events, and an event can wait out a port reset (about 50 ms) while
// a device enumerates.  500 ms of silence means the stack is stuck.
[[nodiscard]] constexpr osfw::TaskConfig pump_config(const osfw::TaskId id, const std::uint32_t priority) noexcept
{
    return {
        .id = id,
        .required = true,
        .priority = priority,
        .stack_bytes = pump_stack_bytes,
        .queue_depth = pump_queue_depth,
        .health_interval = {100'000},
        .max_silence = {500'000},
        .startup_budget = {2'000'000},
        .stop_budget = {1'000'000},
    };
}

enum class StartResult : std::uint8_t
{
    started,
    ready_later, // try again after retry_ms
    failed,
};

// Stack: static StartResult start() noexcept; static void run_slice() noexcept.
template <class Stack> class Pump final : public osfw::AsyncTask<NoCommand>
{
public:
    Pump(osfw::ISupervisor& supervisor, osfw::TaskStorage<NoCommand>& storage) noexcept : AsyncTask{supervisor, storage} {}

private:
    osfw::Result<void> on_start(osfw::StartContext& context) noexcept override { return try_start(context); }

    osfw::Result<void> on_timeout(osfw::DispatchContext& /*context*/) noexcept override { return {}; }

    osfw::Result<void> on_ready(const osfw::ReadySource source, osfw::DispatchContext& context) noexcept override
    {
        if (source == osfw::ReadySource::startup)
        {
            return try_start(context);
        }

        Stack::run_slice();
        notify_ready(osfw::ReadySource::driver);
        return {};
    }

    osfw::Result<osfw::HealthCheckpoint> on_health(osfw::HealthContext& /*context*/) noexcept override
    {
        return osfw::HealthCheckpoint{}; // answering at all means the last slice returned
    }

    osfw::Result<void> on_message(osfw::Message<NoCommand> /*message*/, osfw::DispatchContext& /*context*/) noexcept override { return {}; }

    osfw::Result<void> on_stop(osfw::StopContext& context) noexcept override { return context.report_quiescent(); }

    osfw::Result<void> try_start(osfw::DispatchContext& context) noexcept
    {
        switch (Stack::start())
        {
        case StartResult::started:
            if (const auto ready = context.report_ready(); !ready)
            {
                return ready;
            }

            notify_ready(osfw::ReadySource::driver);
            return {};

        case StartResult::ready_later:
            vTaskDelay(pdMS_TO_TICKS(retry_ms));
            notify_ready(osfw::ReadySource::startup);
            return {};

        case StartResult::failed:
            break;
        }

        return std::unexpected(osfw::Error::driver_fault);
    }
};

} // namespace io::usb
