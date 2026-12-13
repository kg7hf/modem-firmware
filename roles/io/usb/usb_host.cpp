/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// USB host service: TinyUSB host stack on the radio's controller.

#include "usb_host.hpp"

#include "FreeRTOS.h"
#include "task.h"
#include "tusb.h"

#include <osfw/freertos/task_storage.hpp>

#include "hal/console.hpp"
#include "hal/usb.hpp"
#include "image_services.hpp"
#include "usb_pump.hpp"

namespace
{

// The host stack, for Pump.
struct HostStack
{
    static io::usb::StartResult start() noexcept
    {
        const tusb_rhport_init_t init = {.role = TUSB_ROLE_HOST, .speed = TUSB_SPEED_AUTO};

#if IO_USB_DEVICE
        // The device and host stacks share one TinyUSB instance: the device
        // side initialises first.
        if (!tud_inited())
        {
            return io::usb::StartResult::ready_later;
        }
#endif

        if (!hal::usb::prepare(hal::usb::Port::host) || !tusb_init(BOARD_TUH_RHPORT, &init))
        {
            hal::console::write("USBH: tusb_init (host) failed\r\n");
            return io::usb::StartResult::failed;
        }

        hal::console::write("USBH: host stack running\r\n");
        return io::usb::StartResult::started;
    }

    static void run_slice() noexcept { tuh_task_ext(io::usb::slice_ms, false); }
};

constexpr osfw::TaskConfig host_config = io::usb::pump_config({4}, configMAX_PRIORITIES - 2U);

osfw::freertos::StaticTaskStorage<io::usb::NoCommand, io::usb::pump_stack_bytes, io::usb::pump_queue_depth> host_storage;
io::usb::Pump<HostStack> host_service{image::supervisor(), host_storage};

} // namespace

namespace io::usb
{

void start_host() noexcept
{
    image::add_service(host_config, host_service, host_storage);
}

} // namespace io::usb
