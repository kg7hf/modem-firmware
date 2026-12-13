/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Role "control": the station's control plane, and the PC application's
// end of it.
//
// Its service (task ID 5, supervised by the image) runs the ALE1 station
// endpoint (services/ale_station) over the PC link every 10 ms: the
// connection modem-terminal's remote ALE station uses.  The station behind
// it receives and scans, tuning the radio through the radio service
// (link/radio_tuner.hpp); it does not transmit yet (endpoint.hpp).  On an
// image whose USB has no PC link yet (the RT1170 EVK's M4) the service runs
// and does nothing.
//
// On the STM32MP157D-DK1 it runs on the Cortex-M4, beside io (which provides
// the PC link); A7 core 0 runs the streaming decoder, core 1 the block
// decoder.

#include <array>
#include <cstdarg>
#include <cstdint>

#include "FreeRTOS.h"
#include "task.h"

#include <osfw/freertos/task_storage.hpp>
#include <osfw/task.hpp>
#include <osfw/task_config.hpp>
#include <osfw/time.hpp>

#include "endpoint.hpp"
#include "firmware_version.hpp"
#include "hal/console.hpp"
#include "hal/storage.hpp"
#include "hal/system.hpp"
#include "hal/time.hpp"
#include "image_services.hpp"
#include "link/pc_link.hpp"
#include "link/radio_tuner.hpp"
#include "link/tx_render.h"
#include "render_client.hpp"

namespace control
{

namespace
{

// Commands to the control role, to come; the queue holds this placeholder.
struct Command
{
    std::uint8_t unused;
};

constexpr std::size_t stack_bytes = 6144; // the SD card's set-up and a settings block buffer at start
constexpr std::size_t queue_depth = 1;
constexpr osfw::Duration service_period{10'000};

constexpr osfw::TaskConfig config{
    .id = {5},
    .required = true,
    .priority = 2,
    .stack_bytes = stack_bytes,
    .queue_depth = queue_depth,
    .health_interval = {100'000},
    .max_silence = {300'000},
    .startup_budget = {3'000'000}, // the SD card's set-up and the settings read
    .stop_budget = {1'000'000},
};


// The progress revision on_start reports while the storage opens.
std::uint64_t start_progress = 0;

// One received frame (header and the largest payload), the results of one
// request (up to a whole SettingsRecord), and the station's settings
// records.  Large and not zeroed at start (.bss.large.*): on_start clears
// what it uses.
[[gnu::section(".bss.large.ale_rx")]] std::array<std::uint8_t, ale1::frame_max> rx_frame;
[[gnu::section(".bss.large.ale_tx")]] std::array<std::uint8_t, ale_station::Endpoint::tx_min> tx_staging;
[[gnu::section(".bss.large.settings")]] ale_station::settings::Record active_settings;
[[gnu::section(".bss.large.settings")]] ale_station::settings::Record saved_settings;
[[gnu::section(".bss.large.settings")]] ale_station::settings::Record staged_settings;
// The event ring (7 KB with the link events' facts), in the ordinary .bss
// (SRAM1 on the DK1): SRAM4 has no room left for it.
ale_station::EventRing events;
// The reception events' bodies (26 KB), on a board whose modem core decodes
// the radio (CONTROL_RECEPTIONS: the DK1, in the M4's SRAM1).
#if CONTROL_RECEPTIONS
ale_station::ReceptionStore receptions;
ale_station::ReceptionStore* const reception_store = &receptions;
#else
ale_station::ReceptionStore* const reception_store = nullptr;
#endif

// The modem core's transmit renderer (on the DK1, A7-0 through SRAM3); none
// on a platform without one.
ale_station::RenderClient render_client{pxTxRenderMailbox(), pxTxRenderFrame()};

// The saved record's storage: the board's settings region (hal::storage).
bool read_block(const std::uint32_t block, const std::span<std::uint8_t, hal::storage::block_bytes> data) noexcept { return hal::storage::read(block, data); }
bool write_block(const std::uint32_t block, const std::span<const std::uint8_t, hal::storage::block_bytes> data) noexcept { return hal::storage::write(block, data); }
ale_station::BlockDevice settings_region{0, read_block, write_block};
ale_station::SettingsStore settings_store{nullptr};
ale_station::RadioStore radio_store; // the saved radio setup, after the Settings slots

std::array<std::uint8_t, 12> device_id{};

void log(const char* const format, ...) noexcept
{
    std::va_list arguments;
    va_start(arguments, format);
    hal::console::vprint(format, arguments);
    va_end(arguments);
}

class Service final : public osfw::AsyncTask<Command>
{
public:
    Service(osfw::ISupervisor& supervisor, osfw::TaskStorage<Command>& storage) noexcept : AsyncTask{supervisor, storage} {}

private:
    osfw::Result<void> on_start(osfw::StartContext& context) noexcept override
    {
        const hal::system::UniqueId uid = hal::system::unique_id();

        for (std::size_t word = 0; word < uid.size(); ++word)
        {
            for (std::size_t byte = 0; byte < 4U; ++byte)
            {
                device_id[(word * 4U) + byte] = static_cast<std::uint8_t>(uid[word] >> (8U * byte));
            }
        }

        for (ale_station::settings::Record* record : {&active_settings, &saved_settings, &staged_settings})
        {
            record->revision = 0; // none
            record->size = 0;
        }

        events.clear();

        // The saved settings, from the board's storage: the card's set-up
        // and a read, or on a new card the settings file made (a second or
        // more), reporting progress so the start stays supervised.
        settings_region.blocks = hal::storage::open(
            [](void* const start) noexcept {
                auto& start_context = *static_cast<osfw::StartContext*>(start);
                static_cast<void>(start_context.report_progress(++start_progress));
            },
            &context);
        settings_store.attach((settings_region.blocks != 0U) ? &settings_region : nullptr);
        radio_store.attach((settings_region.blocks != 0U) ? &settings_region : nullptr);

        build_endpoint();
        mEndpoint.load_saved();

        if (const auto ready = context.report_ready(); !ready)
        {
            return ready;
        }

        hal::console::print("control: ALE station endpoint %s, %s\r\n", (pc_link::attached() != nullptr) ? "on the PC link" : "idle (no PC link)",
                            (radio_tuner::attached() != nullptr) ? "radio tuner attached" : "no radio");
        return schedule_service(context);
    }

    osfw::Result<void> on_timeout(osfw::DispatchContext& context) noexcept override
    {
        if (const pc_link::Link* link = pc_link::attached(); link != nullptr)
        {
            mEndpoint.service(*link, hal::time::now_us());
        }

        return schedule_service(context);
    }

    osfw::Result<osfw::HealthCheckpoint> on_health(osfw::HealthContext& /*context*/) noexcept override
    {
        return osfw::HealthCheckpoint{}; // available: the endpoint runs on its timer and never blocks
    }

    osfw::Result<void> on_message(osfw::Message<Command> /*message*/, osfw::DispatchContext& /*context*/) noexcept override { return {}; }

    osfw::Result<void> on_ready(osfw::ReadySource /*source*/, osfw::DispatchContext& /*context*/) noexcept override { return {}; }

    osfw::Result<void> on_stop(osfw::StopContext& context) noexcept override { return context.report_quiescent(); }

    [[nodiscard]] static osfw::Result<void> schedule_service(osfw::DispatchContext& context) noexcept
    {
        const auto wake = osfw::Deadline::after(context.now(), service_period);

        if (!wake)
        {
            return std::unexpected(wake.error());
        }

        return context.schedule_timeout(*wake);
    }

    // The endpoint, on the board's links and storage.  Its own frame: the
    // assignment builds a whole Endpoint as a temporary (about 3.6 KiB at
    // -O0), which must be off the stack again before load_saved() validates
    // a saved record (about 2 KiB more); together they overran the stack.
    [[gnu::noinline]] void build_endpoint() noexcept
    {
        mEndpoint = {rx_frame, tx_staging, {device_id, hal::system::boot_id(), firmware_version::firmware, firmware_version::core, log}, {&active_settings, &saved_settings, &staged_settings, &settings_store, &events, reception_store, &radio_store},
                     radio_tuner::attached(), &render_client};
    }

    ale_station::Endpoint mEndpoint{{}, {}, {}, {}, nullptr, nullptr};
};

osfw::freertos::StaticTaskStorage<Command, stack_bytes, queue_depth> storage;
Service service{image::supervisor(), storage};

} // namespace

void start() noexcept
{
    image::add_service(config, service, storage);
}

} // namespace control
