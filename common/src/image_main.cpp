/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The entry point of every image: one core's firmware, holding one or more
// roles.
//
// The board declares each image (cmake/image.cmake: modem_image), and the
// build generates image_config.hpp for it: the roles to start and whether
// this is the boot core.  The sequence is the same on every core:
//
//   hal::system::init()        board, console, clocks (boot core first)
//   secondary: report started  so the boot core knows main() was reached
//   banner, reset cause        (the reset cause on the boot core)
//   hal::watchdog::start()     this core's hardware watchdog
//   image service              added to the supervised services
//   image::start_roles()       each role creates its tasks and adds its
//                              supervised services (image_services.hpp)
//   supervision                os-frameworks BasicWatchdog prepared with
//                              every service, each started, and the task
//                              that feeds the watchdog
//   scheduler
//
// The image's own duty is its first supervised service: on the boot core it
// starts the secondary cores and relays their logs; on a secondary core it
// beats the heartbeat the boot core watches.  The supervisor feeds the
// watchdog only while every required service stays healthy.  Role tasks not
// yet moved onto os-frameworks are not supervised.

#include <array>
#include <cstdint>
#include <span>

#include "FreeRTOS.h"
#include "task.h"

#include <osfw/freertos/scheduler.hpp>
#include <osfw/freertos/task_storage.hpp>
#include <osfw/task.hpp>

#include "firmware_board.hpp"
#include "firmware_version.hpp"
#include "hal/console.hpp"
#include "hal/cores.hpp"
#include "hal/led.hpp"
#include "hal/system.hpp"
#include "hal/time.hpp"
#include "hal/watchdog.hpp"
#include "image_config.hpp"
#include "image_services.hpp"

namespace
{

using osfw::Deadline;
using osfw::Duration;

// The image service takes no commands; its queue holds this placeholder.
struct ImageCommand
{
    std::uint8_t unused;
};

constexpr std::size_t service_stack_bytes = image::is_boot_core ? 4096U : 2048U;
constexpr std::size_t service_queue_depth = 1U;
constexpr std::size_t feeder_stack_bytes = 2048U;

constexpr osfw::TaskConfig service_config{
    .id = {1},
    .required = true,
    .priority = 2,
    .stack_bytes = service_stack_bytes,
    .queue_depth = service_queue_depth,
    .health_interval = {100'000},
    .max_silence = {300'000},
    .startup_budget = {2'000'000}, // the boot core starts the secondary cores here
    .stop_budget = {1'000'000},
};

// Boot to scheduler start: well inside this on every board.
constexpr Duration launch_budget{5'000'000};

constexpr Duration relay_period{20'000};
constexpr Duration heartbeat_period{100'000};

// The boot core's run light: the LED flashes for 100 ms once a second while
// the image service runs, counted in relay periods.  It differs from stage
// 1's even 1 Hz blink on the DK1 (waiting for an update) and its steady
// light (DDR failed).
constexpr std::uint32_t blink_periods = 50;  // 1 s
constexpr std::uint32_t blink_on_periods = 5; // 100 ms
constexpr std::uint32_t heartbeats_per_report = 50;

// Every core's reports: its load every 30 s; its memory 30 s after start,
// when its stacks have been through start-up and the first connections, then
// every 10 minutes.
constexpr std::uint64_t load_report_us = 30'000'000U;
constexpr std::uint64_t first_memory_report_us = 30'000'000U;
constexpr std::uint64_t memory_report_us = 600'000'000U;
constexpr std::size_t report_tasks = 16;
constexpr std::size_t load_report_busiest = 3;

#if (configUSE_TRACE_FACILITY == 1)
// The tasks as the last report saw them.  Only the image service reports.
std::array<TaskStatus_t, report_tasks> task_status{};
#endif

[[nodiscard]] osfw::Result<void> schedule_after(osfw::DispatchContext& context, const Duration delay) noexcept
{
    const auto wake = Deadline::after(context.now(), delay);

    if (!wake)
    {
        return std::unexpected(wake.error());
    }

    return context.schedule_timeout(*wake);
}

// The heap now and at its lowest, and the stack each task has never used,
// to size them from.  Task stacks need configUSE_TRACE_FACILITY.
void report_memory() noexcept
{
    hal::console::print("memory: heap %u of %u bytes free, lowest %u\r\n", static_cast<unsigned>(xPortGetFreeHeapSize()), static_cast<unsigned>(configTOTAL_HEAP_SIZE),
                        static_cast<unsigned>(xPortGetMinimumEverFreeHeapSize()));
#if (configUSE_TRACE_FACILITY == 1)
    const UBaseType_t count = uxTaskGetSystemState(task_status.data(), static_cast<UBaseType_t>(task_status.size()), nullptr);

    for (UBaseType_t i = 0; i < count; ++i)
    {
        hal::console::print("memory: task %s, %u stack bytes never used\r\n", task_status[i].pcTaskName,
                            static_cast<unsigned>(task_status[i].usStackHighWaterMark * sizeof(StackType_t)));
    }
#endif
}

#if (configGENERATE_RUN_TIME_STATS == 1) && (configUSE_TRACE_FACILITY == 1)
// The core's load since the last report: the time no task but idle ran, and
// the busiest tasks' shares.  The kernel counts each task's time at every
// switch (FreeRTOSConfig.h: ullRunTimeCounterUs), so an interrupt's time is
// counted to the task it interrupted.  The first call only takes the baseline:
// the task the scheduler started first is charged with the boot before it.
void report_load(const bool print) noexcept
{
    struct Seen
    {
        UBaseType_t number;
        configRUN_TIME_COUNTER_TYPE run;
    };

    struct Busy
    {
        const char* name;
        configRUN_TIME_COUNTER_TYPE run;
    };

    static std::array<Seen, report_tasks> seen{};
    static std::size_t seen_count = 0;
    static configRUN_TIME_COUNTER_TYPE seen_total = 0;

    configRUN_TIME_COUNTER_TYPE total = 0;
    const UBaseType_t count = uxTaskGetSystemState(task_status.data(), static_cast<UBaseType_t>(task_status.size()), &total);

    if (count == 0U)
    {
        return; // more tasks than report_tasks
    }

    const TaskHandle_t idle_task = xTaskGetIdleTaskHandle();
    configRUN_TIME_COUNTER_TYPE idle = 0;
    std::array<Busy, load_report_busiest> busiest{};
    busiest.fill({"-", 0U});

    for (UBaseType_t i = 0; i < count; ++i)
    {
        const TaskStatus_t& task = task_status[i];
        configRUN_TIME_COUNTER_TYPE before = 0;

        for (std::size_t j = 0; j < seen_count; ++j)
        {
            if (seen[j].number == task.xTaskNumber)
            {
                before = seen[j].run;
                break;
            }
        }

        const configRUN_TIME_COUNTER_TYPE run = task.ulRunTimeCounter - before;

        if (task.xHandle == idle_task)
        {
            idle = run;
            continue;
        }

        for (std::size_t k = 0; k < busiest.size(); ++k)
        {
            if (run > busiest[k].run)
            {
                for (std::size_t m = busiest.size() - 1U; m > k; --m)
                {
                    busiest[m] = busiest[m - 1U];
                }

                busiest[k] = {task.pcTaskName, run};
                break;
            }
        }
    }

    for (UBaseType_t i = 0; i < count; ++i)
    {
        seen[i] = {task_status[i].xTaskNumber, task_status[i].ulRunTimeCounter};
    }

    seen_count = count;
    const configRUN_TIME_COUNTER_TYPE elapsed = total - seen_total;
    seen_total = total;

    if (!print || elapsed == 0U)
    {
        return;
    }

    const auto percent = [elapsed](const configRUN_TIME_COUNTER_TYPE run) noexcept { return static_cast<unsigned>((run * 100U) / elapsed); };
    const configRUN_TIME_COUNTER_TYPE busy = (idle < elapsed) ? (elapsed - idle) : 0U;
    hal::console::print("load: %u%% busy over %u s (%s %u%%, %s %u%%, %s %u%%)\r\n", percent(busy), static_cast<unsigned>(elapsed / 1'000'000U), busiest[0].name,
                        percent(busiest[0].run), busiest[1].name, percent(busiest[1].run), busiest[2].name, percent(busiest[2].run));
}
#else
void report_load(bool /*print*/) noexcept {}
#endif

// The image service's reports, on the core's own clock.
class Reports
{
public:
    void poll() noexcept
    {
        const std::uint64_t now = hal::time::now_us();

        if (mNextLoad == 0U)
        {
            mNextLoad = now + load_report_us;
            mNextMemory = now + first_memory_report_us;
            report_load(false);
            return;
        }

        if (now >= mNextLoad)
        {
            report_load(true);
            mNextLoad = now + load_report_us;
        }

        if (now >= mNextMemory)
        {
            report_memory();
            mNextMemory = now + memory_report_us;
        }
    }

private:
    std::uint64_t mNextLoad = 0;
    std::uint64_t mNextMemory = 0;
};

void report_fault(FirmwareBoard& board) noexcept
{
    if (const auto fault = board.take_unreported())
    {
        hal::console::print("*** critical fault: error %u, task %u, phase %u, at %u ms ***\r\n", static_cast<unsigned>(fault->reason), fault->task ? static_cast<unsigned>(fault->task->value) : 0U,
                            static_cast<unsigned>(fault->phase), static_cast<unsigned>(fault->observed.microseconds / 1000U));
    }
}

// The boot core's duty: start the secondary cores, then relay their logs,
// flash the run light and report its load and memory.
class CoresService final : public osfw::AsyncTask<ImageCommand>
{
public:
    CoresService(osfw::ISupervisor& supervisor, osfw::TaskStorage<ImageCommand>& storage, FirmwareBoard& board) noexcept : AsyncTask{supervisor, storage}, mBoard{board} {}

private:
    osfw::Result<void> on_start(osfw::StartContext& context) noexcept override
    {
        // The platform reports success or the reason on the console; the
        // relay runs either way (a core that faulted while starting still
        // logs why).
        static_cast<void>(hal::cores::start_secondaries());

        if (const auto ready = context.report_ready(); !ready)
        {
            return ready;
        }

        return schedule_after(context, relay_period);
    }

    osfw::Result<void> on_timeout(osfw::DispatchContext& context) noexcept override
    {
        hal::cores::poll();
        report_fault(mBoard);
        mReports.poll();
        mPeriods = (mPeriods + 1U) % blink_periods;
        hal::led::set(mPeriods < blink_on_periods);
        return schedule_after(context, relay_period);
    }

    osfw::Result<osfw::HealthCheckpoint> on_health(osfw::HealthContext& /*context*/) noexcept override
    {
        return osfw::HealthCheckpoint{}; // available: the relay runs on its timer
    }

    osfw::Result<void> on_message(osfw::Message<ImageCommand> /*message*/, osfw::DispatchContext& /*context*/) noexcept override { return {}; }

    osfw::Result<void> on_ready(osfw::ReadySource /*source*/, osfw::DispatchContext& /*context*/) noexcept override { return {}; }

    osfw::Result<void> on_stop(osfw::StopContext& context) noexcept override { return context.report_quiescent(); }

    FirmwareBoard& mBoard;
    std::uint32_t mPeriods = 0;
    Reports mReports;
};

// A secondary core's duty: the heartbeat the boot core watches, and its load
// and memory reports.
class HeartbeatService final : public osfw::AsyncTask<ImageCommand>
{
public:
    HeartbeatService(osfw::ISupervisor& supervisor, osfw::TaskStorage<ImageCommand>& storage, FirmwareBoard& board) noexcept : AsyncTask{supervisor, storage}, mBoard{board} {}

private:
    osfw::Result<void> on_start(osfw::StartContext& context) noexcept override
    {
        if (const auto ready = context.report_ready(); !ready)
        {
            return ready;
        }

        return schedule_after(context, heartbeat_period);
    }

    osfw::Result<void> on_timeout(osfw::DispatchContext& context) noexcept override
    {
        hal::cores::heartbeat();

        if ((++mBeats % heartbeats_per_report) == 0U)
        {
            hal::console::print("alive, tick %u\r\n", static_cast<unsigned>(xTaskGetTickCount()));
        }

        report_fault(mBoard);
        mReports.poll();
        return schedule_after(context, heartbeat_period);
    }

    osfw::Result<osfw::HealthCheckpoint> on_health(osfw::HealthContext& /*context*/) noexcept override
    {
        return osfw::HealthCheckpoint{}; // available: the heartbeat runs on its timer
    }

    osfw::Result<void> on_message(osfw::Message<ImageCommand> /*message*/, osfw::DispatchContext& /*context*/) noexcept override { return {}; }

    osfw::Result<void> on_ready(osfw::ReadySource /*source*/, osfw::DispatchContext& /*context*/) noexcept override { return {}; }

    osfw::Result<void> on_stop(osfw::StopContext& context) noexcept override { return context.report_quiescent(); }

    FirmwareBoard& mBoard;
    std::uint32_t mBeats = 0;
    Reports mReports;
};

using ImageService = std::conditional_t<image::is_boot_core, CoresService, HeartbeatService>;

// Supervision: firmware-lifetime objects with stable addresses.
osfw::freertos::KernelGate gate;
FirmwareBoard board{gate};
osfw::BasicWatchdog supervisor{board, gate};
osfw::freertos::WatchdogTask<feeder_stack_bytes> feeder{supervisor};
osfw::freertos::StaticTaskStorage<ImageCommand, service_stack_bytes, service_queue_depth> service_storage;
ImageService service{supervisor, service_storage, board};

// The supervised services, in the order they were added.  The supervisor
// knows a task by the address of its entry in service_configs, so each is
// bound with that entry.
struct ServiceEntry
{
    osfw::TaskCore* task;
    void* storage;
    image::detail::BindFunction bind;
};

std::array<osfw::TaskConfig, image::max_services> service_configs{};
std::array<ServiceEntry, image::max_services> services{};
std::array<osfw::TaskRecord, image::max_services> records;
std::size_t service_count = 0;
bool service_table_full = false;

void report(const char* const what, const osfw::Result<void>& result) noexcept
{
    if (!result)
    {
        hal::console::print("*** %s failed: error %u ***\r\n", what, static_cast<unsigned>(result.error()));
    }
}

// Prepare the supervisor with every service, start each, then the feeder.  A
// failure is reported; the supervisor then records a boot fault and stops
// feeding, so the watchdog resets the core.  A full service table starts
// nothing, so the watchdog resets the core too.
void start_supervision(const osfw::Result<Deadline>& launch_by) noexcept
{
    if (service_table_full)
    {
        hal::console::print("*** more than %u supervised services: none started ***\r\n", static_cast<unsigned>(image::max_services));
        return;
    }

    if (!launch_by)
    {
        report("launch deadline", std::unexpected(launch_by.error()));
        return;
    }

    const std::span configs{service_configs.data(), service_count};
    report("supervisor prepare", supervisor.prepare(configs, std::span{records.data(), service_count}, *launch_by));

    for (std::size_t i = 0; i < service_count; ++i)
    {
        const ServiceEntry& entry = services[i];
        report("service bind", entry.bind(entry.storage, configs[i]));
        report("service register", entry.task->register_task(true));

        if (const auto started = entry.task->start(); !started)
        {
            report("service start", std::unexpected(started.error()));
        }
    }

    // Feed four times per timeout; the supervisor's own cycle must finish in
    // half of it.
    const std::uint32_t timeout = hal::watchdog::timeout_us();
    report("watchdog feeder start", feeder.start(configMAX_PRIORITIES - 1U, Duration{timeout / 4U}, Duration{timeout / 2U}));
}

[[noreturn]] void halt() noexcept
{
    taskDISABLE_INTERRUPTS();

    for (;;)
    {
    }
}

} // namespace

namespace image
{

osfw::ISupervisor& supervisor() noexcept
{
    return ::supervisor;
}

void detail::add_service(const osfw::TaskConfig& config, osfw::TaskCore& task, void* const storage, const BindFunction bind) noexcept
{
    if (service_count == service_configs.size())
    {
        service_table_full = true;
        return;
    }

    service_configs[service_count] = config;
    services[service_count] = {&task, storage, bind};
    ++service_count;
}

} // namespace image

int main()
{
    hal::system::init();

    if constexpr (!image::is_boot_core)
    {
        hal::cores::report_state(hal::cores::State::started);
    }

    hal::system::print_banner("FreeRTOS");
    hal::console::print("  Version %s, %s\r\n", firmware_version::firmware, firmware_version::core);

    if constexpr (image::is_boot_core)
    {
        hal::console::print("  Reset   %s\r\n", hal::system::to_string(hal::system::reset_cause()));
    }

    if (const auto armed = hal::watchdog::start(); !armed)
    {
        hal::console::print("*** watchdog start failed: error %u ***\r\n", static_cast<unsigned>(armed.error()));
    }

    const auto launch_by = Deadline::after(board.now(), launch_budget);

    image::add_service(service_config, service, service_storage);
    image::start_roles();
    start_supervision(launch_by);

    if constexpr (!image::is_boot_core)
    {
        hal::cores::report_state(hal::cores::State::scheduler_running);
    }

    hal::console::print("Starting the scheduler (watchdog %u ms)\r\n", static_cast<unsigned>(hal::watchdog::timeout_us() / 1000U));
    vTaskStartScheduler();

    // Only reached if there was not enough heap for the idle and timer
    // tasks, or the port's start-up checks failed.
    hal::console::write("Scheduler failed to start\r\n");
    halt();
}

// FreeRTOS hooks (FreeRTOSConfig.h).

#if (configGENERATE_RUN_TIME_STATS == 1)
extern "C" configRUN_TIME_COUNTER_TYPE ullRunTimeCounterUs(void)
{
    return hal::time::now_us();
}
#endif

extern "C" void vApplicationMallocFailedHook(void)
{
    // configTOTAL_HEAP_SIZE in the image's FreeRTOSConfig.h sets the heap.
    taskDISABLE_INTERRUPTS();
    hal::console::write("\r\n*** malloc failed ***\r\n");
    halt();
}

extern "C" void vApplicationStackOverflowHook(TaskHandle_t /*task*/, char* task_name)
{
    taskDISABLE_INTERRUPTS();
    hal::console::print("\r\n*** stack overflow in task '%s' ***\r\n", task_name);
    halt();
}

extern "C" void vAssertCalled(const char* file, unsigned long line)
{
    volatile std::uint32_t resume = 0;

    taskDISABLE_INTERRUPTS();
    hal::console::print("\r\n*** assert failed: %s:%u ***\r\n", file, static_cast<unsigned>(line));

    // Set resume to non-zero in the debugger to step back to the assert.
    while (resume == 0U)
    {
    }

    taskENABLE_INTERRUPTS();
}
