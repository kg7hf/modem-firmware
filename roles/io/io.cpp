/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Role "io": USB to the PC and to the radio (later the codec).
//
// On the STM32MP157D-DK1 it runs on the Cortex-M4.  On the SK-AM64 (M4F) it
// runs the host side only: the PC link is the platform's UART, so there is
// no USB device stack (IO_USB_DEVICE=0, roles/io/role.cmake).  What the role needs from
// the hardware is behind hal:: (console, USB controllers); the radio itself
// is the radio host service.
//
// The role's tasks are os-frameworks services supervised by the image
// (image_services.hpp): the USB device stack (task ID 3, not on the SK), the
// radio service (2), the radio's receive forwarder (6) and the USB host
// stack (4).

#include <cstdarg>

#include <osfw/freertos/task_storage.hpp>

#include "hal/console.hpp"
#include "image_services.hpp"
#include "radio_host_port.h"
#include "radio_service.hpp"
#include "usb/usb_device.hpp"
#include "usb/usb_host.hpp"

namespace io
{

namespace
{

constexpr osfw::TaskConfig radio_config = radio::config({2});

osfw::freertos::StaticTaskStorage<radio::Event, radio::stack_bytes, radio::queue_depth> radio_storage;
radio::Service radio_service{image::supervisor(), radio_storage};

// The radio's receive audio to the modem core, in its own task so the
// radio service's CI-V/CAT exchanges never stall it (radio_service.hpp).
constexpr osfw::TaskConfig receiver_config = radio::receiver_config({6});
osfw::freertos::StaticTaskStorage<radio::ReceiverCommand, radio::receiver_stack_bytes, radio::receiver_queue_depth> receiver_storage;
radio::Receiver receiver{image::supervisor(), receiver_storage};

} // namespace

void start() noexcept
{
#if IO_USB_DEVICE
    usb::start_device();
#endif
    radio_service.attach(); // before the host: it takes the serial-port events
    image::add_service(radio_config, radio_service, radio_storage);
    image::add_service(receiver_config, receiver, receiver_storage);
    usb::start_host();
}

} // namespace io

// Log hooks for the C code this role brings in: TinyUSB's debug print
// (CFG_TUSB_DEBUG_PRINTF) and the radio host service's log
// (radio_host_port.h).  Both go to this core's console.

extern "C" int tinyusb_log_printf(const char* format, ...)
{
    std::va_list arguments;
    va_start(arguments, format);
    hal::console::vprint(format, arguments);
    va_end(arguments);
    return 0;
}

extern "C" void vRadioHostLog(const char* format, ...)
{
    std::va_list arguments;
    va_start(arguments, format);
    hal::console::vprint(format, arguments);
    va_end(arguments);
}
