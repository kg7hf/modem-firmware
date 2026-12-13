/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// USB device service: TinyUSB device stack, and its CDC ACM function as the
// PC link (link/pc_link.hpp) the control role's station endpoint uses.

#include "usb_device.hpp"

#include <atomic>
#include <cstdint>
#include <span>

#include "FreeRTOS.h"
#include "task.h"
#include "tusb.h"

#include <osfw/freertos/task_storage.hpp>

#include "hal/console.hpp"
#include "hal/usb.hpp"
#include "image_services.hpp"
#include "link/pc_link.hpp"
#include "usb_pump.hpp"

namespace
{

// The device stack, for Pump.
struct DeviceStack
{
    static io::usb::StartResult start() noexcept
    {
        const tusb_rhport_init_t init = {.role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_AUTO};

        if (!hal::usb::prepare(hal::usb::Port::device))
        {
            return io::usb::StartResult::failed;
        }

        if (!tusb_init(BOARD_TUD_RHPORT, &init))
        {
            hal::console::write("USB: tusb_init failed\r\n");
            return io::usb::StartResult::failed;
        }

        hal::console::write("USB: device stack running\r\n");
        return io::usb::StartResult::started;
    }

    static void run_slice() noexcept { tud_task_ext(io::usb::slice_ms, false); }
};

constexpr osfw::TaskConfig device_config = io::usb::pump_config({3}, configMAX_PRIORITIES - 2U);

osfw::freertos::StaticTaskStorage<io::usb::NoCommand, io::usb::pump_stack_bytes, io::usb::pump_queue_depth> device_storage;
io::usb::Pump<DeviceStack> device_service{image::supervisor(), device_storage};

// The PC link over CDC.  A transport reset (the PC drives DTR low, or the
// device is unconfigured) drops TinyUSB's buffered bytes in both directions
// and moves the generation on, so the endpoint starts a fresh stream.
std::atomic<std::uint32_t> link_generation{1};
std::atomic<bool> link_dtr{false};

bool link_connected() noexcept
{
    return tud_mounted() && link_dtr.load();
}

std::uint32_t link_current_generation() noexcept
{
    return link_generation.load();
}

std::size_t link_read(const std::span<std::uint8_t> buffer) noexcept
{
    return (tud_cdc_available() != 0U) ? tud_cdc_read(buffer.data(), static_cast<std::uint32_t>(buffer.size())) : 0U;
}

std::size_t link_write(const std::uint32_t generation, const std::span<const std::uint8_t> bytes) noexcept
{
    if (generation != link_generation.load() || !link_connected())
    {
        return 0;
    }

    const std::uint32_t taken = tud_cdc_write(bytes.data(), static_cast<std::uint32_t>(bytes.size()));
    tud_cdc_write_flush();
    return taken;
}

void link_reset() noexcept
{
    if (link_generation.fetch_add(1) + 1U == 0U)
    {
        link_generation.store(1); // never zero
    }

    tud_cdc_read_flush();
    static_cast<void>(tud_cdc_write_clear());
}

constexpr pc_link::Link cdc_link{link_connected, link_current_generation, link_read, link_write};

} // namespace

namespace io::usb
{

void start_device() noexcept
{
    pc_link::attach(cdc_link);
    image::add_service(device_config, device_service, device_storage);
}

} // namespace io::usb

// TinyUSB time hooks, from the FreeRTOS tick.

extern "C" std::uint32_t tusb_time_millis_api(void)
{
    return static_cast<std::uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

extern "C" void tusb_time_delay_ms_api(std::uint32_t milliseconds)
{
    vTaskDelay(pdMS_TO_TICKS(milliseconds));
}

// TinyUSB device callbacks, in the device service's task.

extern "C" void tud_mount_cb(void)
{
    hal::console::write("USB: configured by the host\r\n");
}

extern "C" void tud_umount_cb(void)
{
    link_dtr.store(false);
    link_reset();
    hal::console::write("USB: unconfigured\r\n");
}

extern "C" void tud_suspend_cb(bool /*remote_wakeup_en*/)
{
    hal::console::write("USB: suspended\r\n");
}

extern "C" void tud_resume_cb(void)
{
    hal::console::write("USB: resumed\r\n");
}

// DTR is the PC link's transport-reset handshake (ALE1 wire reference,
// section 2): low resets the stream, high holds it open.  RTS means nothing.
extern "C" void tud_cdc_line_state_cb(std::uint8_t /*itf*/, bool dtr, bool rts)
{
    if (!dtr)
    {
        link_reset();
    }

    link_dtr.store(dtr);
    hal::console::print("USB: CDC line state DTR %u RTS %u\r\n", dtr ? 1U : 0U, rts ? 1U : 0U);
}
