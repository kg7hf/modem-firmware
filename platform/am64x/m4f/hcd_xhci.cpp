/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// TinyUSB's host controller driver (host/hcd.h) on the SK-AM64's USB0 xHCI
// (xhci.hpp), for the io role on the M4F (roles/io/README.md, "On the
// SK-AM64").
//
// Polled: USB0's interrupt has no wire to the M4F, so a FreeRTOS timer
// calls hcd_int_handler() every tick (1 ms).  One recursive mutex
// serializes the timer and TinyUSB's host task around the core.
//
// What an xHCI does differently from the EHCI TinyUSB expects:
//   - Addresses.  TinyUSB opens EP0 at address 0, reads 8 bytes of the
//     device descriptor, sends SET_ADDRESS from address 0 and reopens EP0
//     at the new address.  An xHCI assigns addresses itself.  So opening
//     address 0's EP0 enables a slot and addresses it with BSR (the slot
//     answers at address 0), and SET_ADDRESS is not sent: it becomes
//     Address Device without BSR, completed locally, and the slot moves to
//     the new address.
//   - Control transfers.  TinyUSB submits the setup, data and status stages
//     one by one and waits for each; an xHCI runs them as one TD.  So the
//     setup completes at once, the TD is queued with the data stage (or
//     with the status stage when there is no data), and the status stage
//     then completes at once.  Control data goes through the core's DMA
//     buffer, so any TinyUSB buffer works.
//   - Hubs.  A device behind a hub gets a route string, and a full- or
//     low-speed device behind a high-speed hub gets that hub's TT (slot and
//     port); a hub's slot gets Hub, MTT, its port count and TT think time,
//     snooped from its descriptors.
//
//   - Isochronous.  The radio host's own API (ehci_iso.h: open, close,
//     stats, a callback per packet) is implemented here on isoch TDs; the
//     audio class calls it after SET_INTERFACE, so the stream's endpoint is
//     configured at open.

#include <cstdint>
#include <cstring>

#include "FreeRTOS.h"
#include "semphr.h"
#include "timers.h"

#include "tusb_option.h"
#include "host/hcd.h"
#include "host/usbh.h"

extern "C"
{
#include "ehci_iso.h" // a C header without extern "C" guards
}

#include "hal/console.hpp"
#include "xhci.hpp"

namespace
{

constexpr unsigned addresses = CFG_TUH_DEVICE_MAX + CFG_TUH_HUB + 1U; // 0: the device being enumerated

enum class Stage : std::uint8_t
{
    idle,
    setup_sent,    // the setup "completed"; waiting for the data or status stage
    data_queued,   // the TD runs, reported at the data stage
    data_done,     // waiting for the status stage, which completes at once
    status_queued, // a TD without data runs, reported at the status stage
    fake_status,   // SET_ADDRESS done locally; the status stage completes at once
};

struct Control
{
    std::uint8_t setup[8]{};
    Stage stage = Stage::idle;
    std::uint16_t length = 0;
    std::uint8_t* buffer = nullptr;
    std::uint8_t ep_addr = 0;
    xhci::ControlTrbs trbs{};
    std::uint32_t bytes = 0;
};

struct Endpoint
{
    std::uint8_t ep_addr = 0;
    std::uintptr_t trb = 0;
    std::uint32_t length = 0;
    std::uint8_t iso_stream = 0; // an isochronous stream's ID + 1
};

// The radio host's isochronous streams (ehci_iso.h), one packet per 1 ms
// frame on a full-speed endpoint, each with a ring of TDs that start as
// soon as possible after the one before: 16 frames of slack for the 1 ms
// poll.  A completion goes to the callback (IN) or is counted (OUT), in
// ring order, and its TD is queued again at once.
constexpr unsigned iso_streams = EHCI_ISO_STREAM_MAX;
constexpr unsigned iso_ring = 16U;
constexpr std::uint8_t iso_interval_1ms = 3U; // 2^3 x 125 us

struct IsoStream
{
    bool open = false;
    bool in = false;
    std::uint8_t daddr = 0;
    std::uint8_t slot = 0;
    std::uint8_t dci = 0;
    std::uint16_t max_packet = 0;
    unsigned next = 0; // the TD expected to complete next
    std::uintptr_t trb[iso_ring]{};
    std::uint16_t armed[iso_ring]{};
    ehci_iso_cb_t cb = nullptr;
    void* ctx = nullptr;
    ehci_iso_stats_t stats{};
};

IsoStream iso[iso_streams];
CFG_TUH_MEM_SECTION CFG_TUH_MEM_ALIGN std::uint8_t iso_buffer[iso_streams][iso_ring][EHCI_ISO_PACKET_MAX];

struct Device
{
    std::uint8_t slot = 0;
    xhci::Speed speed = xhci::Speed::none;
    unsigned root_port = 0;
    std::uint32_t route = 0;
    std::uint8_t depth = 0; // hubs between it and the root port
    std::uint8_t tt_slot = 0;
    std::uint8_t tt_port = 0;
    bool parent_multi_tt = false;
    std::uint16_t ep0_max_packet = 8;
    bool hub = false;
    bool multi_tt = false;       // as a hub: one TT per port
    bool hub_update = false;     // its hub descriptor arrived: update the slot
    std::uint8_t hub_ports = 0;
    std::uint8_t think_time = 0;
    bool ep0_halted = false;
    Endpoint endpoints[32]{};    // by DCI
};

class Driver final : public xhci::Handler
{
public:
    void on_transfer(std::uint8_t slot, std::uint8_t dci, std::uint8_t code, std::uint32_t residual, std::uintptr_t trb) noexcept override;
    void on_port(unsigned port) noexcept override;
};

Driver driver;
Device devices[addresses];
Control controls[addresses];
std::uint8_t owner[17]; // slot -> TinyUSB address
unsigned root_port = 1;

StaticSemaphore_t lock_storage;
SemaphoreHandle_t lock = nullptr;
StaticTimer_t poll_timer_storage;
TimerHandle_t poll_timer = nullptr;

class Locked
{
public:
    Locked() noexcept { xSemaphoreTakeRecursive(lock, portMAX_DELAY); }
    ~Locked() { xSemaphoreGiveRecursive(lock); }
    Locked(const Locked&) = delete;
    Locked& operator=(const Locked&) = delete;
};

// The events TinyUSB's host stack takes, filled as its own inline helpers
// in host/hcd.h fill them.
void complete(const std::uint8_t daddr, const std::uint8_t ep_addr, const std::uint32_t bytes, const xfer_result_t result) noexcept
{
    hcd_event_t event{};
    event.rhport = 0;
    event.event_id = HCD_EVENT_XFER_COMPLETE;
    event.dev_addr = daddr;
    event.xfer_complete.ep_addr = ep_addr;
    event.xfer_complete.result = result;
    event.xfer_complete.len = bytes;
    hcd_event_handler(&event, false);
}

void connection(const bool attached) noexcept
{
    hcd_event_t event{};
    event.rhport = 0;
    event.event_id = attached ? HCD_EVENT_DEVICE_ATTACH : HCD_EVENT_DEVICE_REMOVE;
    event.connection.hub_addr = 0;
    event.connection.hub_port = 0;
    hcd_event_handler(&event, false);
}

[[nodiscard]] xfer_result_t result_of(const std::uint8_t code) noexcept
{
    if (code == xhci::success || code == xhci::short_packet)
    {
        return XFER_RESULT_SUCCESS;
    }

    return (code == xhci::stall) ? XFER_RESULT_STALLED : XFER_RESULT_FAILED;
}

[[nodiscard]] xhci::Speed from_tusb(const std::uint8_t speed) noexcept
{
    switch (speed)
    {
    case TUSB_SPEED_HIGH:
        return xhci::Speed::high;
    case TUSB_SPEED_LOW:
        return xhci::Speed::low;
    default:
        return xhci::Speed::full;
    }
}

[[nodiscard]] Device* device(const std::uint8_t daddr) noexcept
{
    return (daddr < addresses && devices[daddr].slot != 0U) ? &devices[daddr] : nullptr;
}

[[nodiscard]] constexpr std::uint8_t dci_of(const std::uint8_t ep_addr) noexcept
{
    return static_cast<std::uint8_t>(((ep_addr & 0x0FU) * 2U) + (((ep_addr & 0x80U) != 0U) ? 1U : 0U));
}

[[nodiscard]] xhci::Attach attach_of(const Device& dev) noexcept
{
    return {dev.root_port, dev.speed, dev.route, dev.tt_slot, dev.tt_port, dev.parent_multi_tt, dev.ep0_max_packet};
}

// Work an event could not do (it needs a command): before the next request.
void settle(Device& dev) noexcept
{
    if (dev.ep0_halted)
    {
        dev.ep0_halted = !xhci::reset_endpoint(dev.slot, 1U);
    }

    if (dev.hub_update)
    {
        dev.hub_update = false;

        if (!xhci::set_hub(dev.slot, dev.hub_ports, dev.multi_tt, dev.think_time))
        {
            hal::console::print("USBH: xHCI: slot %u: hub fields not accepted\r\n", dev.slot);
        }
    }
}

// What the driver must know from the descriptors that pass by.
void snoop(Device& dev, const Control& ctl) noexcept
{
    const std::uint8_t* const data = xhci::control_buffer();
    const std::uint8_t descriptor = ctl.setup[3];

    if (ctl.setup[0] == 0x80U && ctl.setup[1] == 6U && descriptor == 1U && ctl.bytes >= 8U)
    {
        dev.ep0_max_packet = data[7];
        dev.hub = data[4] == 9U;
        dev.multi_tt = data[6] == 2U;
    }

    if (ctl.setup[0] == 0xA0U && ctl.setup[1] == 6U && descriptor == 0x29U && ctl.bytes >= 5U)
    {
        dev.hub_ports = data[2];
        dev.think_time = static_cast<std::uint8_t>((data[3] >> 5U) & 3U);
        dev.hub_update = true;
    }
}

void finish_control(const std::uint8_t daddr, const std::uint8_t code) noexcept
{
    Control& ctl = controls[daddr];
    Device& dev = devices[daddr];
    const xfer_result_t result = result_of(code);

    if (code == xhci::stall)
    {
        dev.ep0_halted = true;
    }

    if (ctl.stage == Stage::data_queued)
    {
        if (result == XFER_RESULT_SUCCESS)
        {
            if ((ctl.setup[0] & 0x80U) != 0U && ctl.buffer != nullptr)
            {
                std::memcpy(ctl.buffer, xhci::control_buffer(), ctl.bytes);
            }

            snoop(dev, ctl);
            ctl.stage = Stage::data_done;
        }
        else
        {
            ctl.stage = Stage::idle;
        }

        complete(daddr, ctl.ep_addr, (result == XFER_RESULT_SUCCESS) ? ctl.bytes : 0U, result);
        return;
    }

    if (ctl.stage == Stage::status_queued)
    {
        ctl.stage = Stage::idle;
        complete(daddr, ctl.ep_addr, 0U, result);
    }
}

// Queue TD i of a stream: IN for a full packet, OUT with what the callback
// gives.
void iso_arm(IsoStream& s, const unsigned sid, const unsigned i) noexcept
{
    std::uint8_t* const buffer = iso_buffer[sid][i];
    std::uint16_t length = s.max_packet;

    if (!s.in)
    {
        length = s.cb(s.ctx, buffer, s.max_packet);
        length = (length > s.max_packet) ? s.max_packet : length;
    }

    s.armed[i] = length;

    if (!xhci::queue_isoch(s.slot, s.dci, reinterpret_cast<std::uintptr_t>(buffer), length, s.in, s.trb[i]))
    {
        s.trb[i] = 0U;
        ++s.stats.errors;
    }
}

void iso_complete(IsoStream& s, const unsigned sid, const unsigned i, const bool ok, const std::uint32_t residual) noexcept
{
    std::uint16_t length = 0;

    if (!ok)
    {
        ++s.stats.errors;
    }
    else
    {
        length = s.in ? static_cast<std::uint16_t>(s.armed[i] - ((residual < s.armed[i]) ? residual : s.armed[i])) : s.armed[i];
    }

    ++s.stats.packets;
    s.stats.bytes += length;

    if (s.in)
    {
        static_cast<void>(s.cb(s.ctx, iso_buffer[sid][i], length));
    }

    iso_arm(s, sid, i);
    s.next = (i + 1U) % iso_ring;
}

// A stream's Transfer Event.  TDs complete in ring order; one the
// controller reported nothing for (skipped) counts as an error.  Ring
// underrun and overrun events carry no TRB: counted only.
void iso_event(const unsigned sid, const std::uint8_t code, const std::uint32_t residual, const std::uintptr_t trb) noexcept
{
    IsoStream& s = iso[sid];

    if (!s.open)
    {
        return;
    }

    if (trb == 0U)
    {
        ++s.stats.errors;
        return;
    }

    unsigned k = s.next;
    unsigned steps = 0;

    while (s.trb[k] != trb && steps < iso_ring)
    {
        k = (k + 1U) % iso_ring;
        ++steps;
    }

    if (steps == iso_ring)
    {
        return; // not one of this stream's queued TDs
    }

    while (s.next != k)
    {
        iso_complete(s, sid, s.next, false, 0U);
    }

    iso_complete(s, sid, k, code == xhci::success || code == xhci::short_packet, residual);
}

void iso_forget(const std::uint8_t daddr) noexcept
{
    for (IsoStream& s : iso)
    {
        if (s.open && s.daddr == daddr)
        {
            s.open = false; // the slot goes with its endpoints
        }
    }
}

void Driver::on_transfer(const std::uint8_t slot, const std::uint8_t dci, const std::uint8_t code, const std::uint32_t residual, const std::uintptr_t trb) noexcept
{
    if (slot == 0U || slot > 16U)
    {
        return;
    }

    const std::uint8_t daddr = owner[slot];
    Device& dev = devices[daddr];

    if (dev.slot != slot)
    {
        return; // a late event for a closed slot
    }

    if (dci == 1U)
    {
        Control& ctl = controls[daddr];

        if (trb == ctl.trbs.data && ctl.trbs.data != 0U)
        {
            if (code == xhci::short_packet)
            {
                ctl.bytes = ctl.length - residual;
                return; // the status stage still completes
            }

            if (code == xhci::success)
            {
                return;
            }
        }

        finish_control(daddr, code);
        return;
    }

    Endpoint& ep = dev.endpoints[dci];

    if (ep.iso_stream != 0U)
    {
        iso_event(ep.iso_stream - 1U, code, residual, trb);
        return;
    }

    if (ep.trb == 0U || trb != ep.trb)
    {
        return;
    }

    ep.trb = 0U;
    const xfer_result_t result = result_of(code);
    complete(daddr, ep.ep_addr, (result == XFER_RESULT_SUCCESS) ? ep.length - residual : 0U, result);
}

void Driver::on_port(const unsigned port) noexcept
{
    if (port != root_port)
    {
        return;
    }

    const std::uint32_t status = xhci::portsc(port);
    // Leave PRC alone: hcd_port_reset_end() waits for it.
    xhci::clear_port_changes(port, status & xhci::changes_but_reset);

    if ((status & xhci::change_connect) != 0U)
    {
        connection((status & xhci::port_connect) != 0U);
    }
}

void poll_tick(TimerHandle_t /*timer*/) noexcept
{
    hcd_int_handler(0, false);
}

// Open address 0's EP0: a slot for the device being enumerated, addressed
// with BSR so it answers at address 0.
[[nodiscard]] bool open_address0() noexcept
{
    Device& dev = devices[0];

    if (dev.slot != 0U)
    {
        xhci::disable_slot(dev.slot); // an enumeration that did not finish
    }

    dev = Device{};
    tuh_bus_info_t bus{};
    tuh_bus_info_get(0, &bus);
    dev.speed = from_tusb(bus.speed);

    if (bus.hub_addr == 0U)
    {
        dev.root_port = root_port;
    }
    else
    {
        const Device* const hub = device(bus.hub_addr);

        if (hub == nullptr)
        {
            return false;
        }

        dev.root_port = hub->root_port;
        dev.depth = static_cast<std::uint8_t>(hub->depth + 1U);
        dev.route = hub->route | (static_cast<std::uint32_t>(bus.hub_port > 15U ? 15U : bus.hub_port) << (4U * hub->depth));

        if (dev.speed != xhci::Speed::high)
        {
            const bool hub_high = hub->speed == xhci::Speed::high;
            dev.tt_slot = hub_high ? hub->slot : hub->tt_slot;
            dev.tt_port = hub_high ? bus.hub_port : hub->tt_port;
            dev.parent_multi_tt = hub_high ? hub->multi_tt : hub->parent_multi_tt;
        }
    }

    dev.ep0_max_packet = (dev.speed == xhci::Speed::high) ? 64U : 8U;
    dev.slot = xhci::enable_slot();

    if (dev.slot == 0U)
    {
        return false;
    }

    owner[dev.slot] = 0U;

    if (!xhci::address_device(dev.slot, attach_of(dev), true))
    {
        xhci::disable_slot(dev.slot);
        dev = Device{};
        return false;
    }

    return true;
}

// SET_ADDRESS from address 0: Address Device without BSR; the slot moves.
[[nodiscard]] bool set_address(const std::uint8_t new_address) noexcept
{
    if (new_address == 0U || new_address >= addresses || devices[0].slot == 0U)
    {
        return false;
    }

    Device& dev = devices[0];

    if (!xhci::address_device(dev.slot, attach_of(dev), false))
    {
        return false;
    }

    if (devices[new_address].slot != 0U)
    {
        xhci::disable_slot(devices[new_address].slot);
    }

    devices[new_address] = dev;
    owner[dev.slot] = new_address;
    dev = Device{};
    return true;
}

[[nodiscard]] std::uint8_t interval_of(const xhci::Speed speed, const tusb_desc_endpoint_t& desc) noexcept
{
    const unsigned b_interval = (desc.bInterval == 0U) ? 1U : desc.bInterval;
    const bool iso = desc.bmAttributes.xfer == TUSB_XFER_ISOCHRONOUS;

    if (speed == xhci::Speed::high || iso)
    {
        const unsigned exponent = (b_interval > 16U ? 16U : b_interval) - 1U + ((speed == xhci::Speed::high) ? 0U : 3U);
        return static_cast<std::uint8_t>(exponent > 15U ? 15U : exponent);
    }

    unsigned exponent = 3U; // FS/LS interrupt: bInterval frames, in 125 us units
    while ((1U << (exponent + 1U)) <= b_interval * 8U && exponent < 10U)
    {
        ++exponent;
    }

    return static_cast<std::uint8_t>(exponent);
}

} // namespace

extern "C"
{

bool hcd_dcache_clean(void const* /*addr*/, uint32_t /*data_size*/)
{
    return true; // the M4F has no cache
}

bool hcd_dcache_invalidate(void const* /*addr*/, uint32_t /*data_size*/)
{
    return true;
}

bool hcd_dcache_clean_invalidate(void const* /*addr*/, uint32_t /*data_size*/)
{
    return true;
}

bool hcd_configure(uint8_t /*rhport*/, uint32_t /*cfg_id*/, const void* /*cfg_param*/)
{
    return false;
}

bool hcd_init(uint8_t /*rhport*/, const tusb_rhport_init_t* /*rh_init*/)
{
    if (lock == nullptr)
    {
        lock = xSemaphoreCreateRecursiveMutexStatic(&lock_storage);
        poll_timer = xTimerCreateStatic("usb0", 1, pdTRUE, nullptr, poll_tick, &poll_timer_storage);
    }

    Locked locked;

    if (!xhci::start(driver))
    {
        hal::console::write("USBH: xHCI did not start\r\n");
        return false;
    }

    root_port = xhci::usb2_port();
    const std::uint32_t status = xhci::portsc(root_port);
    xhci::clear_port_changes(root_port, status & xhci::changes_but_reset);

    if ((status & xhci::port_connect) != 0U)
    {
        connection(true);
    }

    return true;
}

bool hcd_deinit(uint8_t /*rhport*/)
{
    return false;
}

void hcd_int_handler(uint8_t /*rhport*/, bool /*in_isr*/)
{
    Locked locked;
    xhci::poll();
}

void hcd_int_enable(uint8_t /*rhport*/)
{
    if (poll_timer != nullptr)
    {
        xTimerStart(poll_timer, 0);
    }
}

void hcd_int_disable(uint8_t /*rhport*/)
{
    if (poll_timer != nullptr)
    {
        xTimerStop(poll_timer, 0);
    }
}

uint32_t hcd_frame_number(uint8_t /*rhport*/)
{
    return xhci::microframe() >> 3U;
}

bool hcd_port_connect_status(uint8_t /*rhport*/)
{
    return (xhci::portsc(root_port) & xhci::port_connect) != 0U;
}

void hcd_port_reset(uint8_t /*rhport*/)
{
    Locked locked;
    xhci::port_reset_start(root_port);
}

void hcd_port_reset_end(uint8_t /*rhport*/)
{
    Locked locked;
    static_cast<void>(xhci::port_reset_finish(root_port));
}

tusb_speed_t hcd_port_speed_get(uint8_t /*rhport*/)
{
    switch (xhci::port_speed(xhci::portsc(root_port)))
    {
    case xhci::Speed::high:
        return TUSB_SPEED_HIGH;
    case xhci::Speed::low:
        return TUSB_SPEED_LOW;
    default:
        return TUSB_SPEED_FULL;
    }
}

void hcd_device_close(uint8_t /*rhport*/, uint8_t dev_addr)
{
    Locked locked;

    if (Device* const dev = device(dev_addr); dev != nullptr)
    {
        iso_forget(dev_addr);
        xhci::disable_slot(dev->slot);
        owner[dev->slot] = 0U;
        *dev = Device{};
    }

    if (dev_addr < addresses)
    {
        controls[dev_addr] = Control{};
    }
}

bool hcd_edpt_open(uint8_t /*rhport*/, uint8_t daddr, tusb_desc_endpoint_t const* ep_desc)
{
    Locked locked;
    const std::uint8_t ep_addr = ep_desc->bEndpointAddress;

    if ((ep_addr & 0x0FU) == 0U)
    {
        if (daddr == 0U)
        {
            return open_address0();
        }

        Device* const dev = device(daddr);

        if (dev == nullptr)
        {
            return false;
        }

        const auto max_packet = static_cast<std::uint16_t>(tu_edpt_packet_size(ep_desc));

        if (max_packet != dev->ep0_max_packet)
        {
            dev->ep0_max_packet = max_packet;
            return xhci::set_ep0_max_packet(dev->slot, max_packet);
        }

        return true;
    }

    Device* const dev = device(daddr);

    if (dev == nullptr)
    {
        return false;
    }

    settle(*dev);
    const bool in = (ep_addr & 0x80U) != 0U;
    xhci::EndpointType type = in ? xhci::EndpointType::bulk_in : xhci::EndpointType::bulk_out;

    switch (ep_desc->bmAttributes.xfer)
    {
    case TUSB_XFER_INTERRUPT:
        type = in ? xhci::EndpointType::interrupt_in : xhci::EndpointType::interrupt_out;
        break;
    case TUSB_XFER_ISOCHRONOUS:
        type = in ? xhci::EndpointType::iso_in : xhci::EndpointType::iso_out;
        break;
    default:
        break;
    }

    const std::uint16_t raw = tu_le16toh(ep_desc->wMaxPacketSize);
    const bool periodic = ep_desc->bmAttributes.xfer == TUSB_XFER_INTERRUPT || ep_desc->bmAttributes.xfer == TUSB_XFER_ISOCHRONOUS;
    const xhci::EndpointConfig config{dci_of(ep_addr), type, static_cast<std::uint16_t>(raw & 0x7FFU),
                                      static_cast<std::uint8_t>((periodic && dev->speed == xhci::Speed::high) ? ((raw >> 11U) & 3U) : 0U),
                                      periodic ? interval_of(dev->speed, *ep_desc) : std::uint8_t{0}};

    if (!xhci::configure_endpoint(dev->slot, config))
    {
        hal::console::print("USBH: xHCI: address %u endpoint 0x%02x not configured\r\n", daddr, ep_addr);
        return false;
    }

    dev->endpoints[config.dci] = Endpoint{ep_addr, 0U, 0U};
    return true;
}

bool hcd_edpt_close(uint8_t /*rhport*/, uint8_t daddr, uint8_t ep_addr)
{
    Locked locked;
    Device* const dev = device(daddr);
    return dev == nullptr || xhci::drop_endpoint(dev->slot, dci_of(ep_addr));
}

bool hcd_setup_send(uint8_t /*rhport*/, uint8_t daddr, uint8_t const setup_packet[8])
{
    Locked locked;
    Device* const dev = device(daddr);

    if (dev == nullptr)
    {
        return false;
    }

    settle(*dev);
    Control& ctl = controls[daddr];
    ctl = Control{};
    std::memcpy(ctl.setup, setup_packet, sizeof(ctl.setup));
    ctl.length = static_cast<std::uint16_t>(setup_packet[6] | (setup_packet[7] << 8U));

    if (daddr == 0U && setup_packet[0] == 0x00U && setup_packet[1] == 5U) // SET_ADDRESS
    {
        if (!set_address(setup_packet[2]))
        {
            return false;
        }

        ctl.stage = Stage::fake_status;
    }
    else
    {
        if (ctl.length > xhci::control_buffer_bytes)
        {
            return false;
        }

        ctl.stage = Stage::setup_sent;
    }

    complete(daddr, 0x00U, 8U, XFER_RESULT_SUCCESS);
    return true;
}

bool hcd_edpt_xfer(uint8_t /*rhport*/, uint8_t daddr, uint8_t ep_addr, uint8_t* buffer, uint16_t buflen)
{
    Locked locked;

    if ((ep_addr & 0x0FU) == 0U)
    {
        Control& ctl = controls[daddr];

        if (ctl.stage == Stage::fake_status || ctl.stage == Stage::data_done)
        {
            ctl.stage = Stage::idle;
            complete(daddr, ep_addr, 0U, XFER_RESULT_SUCCESS);
            return true;
        }

        Device* const dev = device(daddr);

        if (dev == nullptr || ctl.stage != Stage::setup_sent)
        {
            return false;
        }

        ctl.ep_addr = ep_addr;
        ctl.buffer = buffer;
        ctl.bytes = ctl.length;
        const bool data_stage = ctl.length != 0U;

        if (data_stage && (ctl.setup[0] & 0x80U) == 0U && buffer != nullptr)
        {
            std::memcpy(xhci::control_buffer(), buffer, ctl.length);
        }

        ctl.stage = data_stage ? Stage::data_queued : Stage::status_queued;
        static_cast<void>(buflen);
        return xhci::queue_control(dev->slot, ctl.setup, reinterpret_cast<std::uintptr_t>(xhci::control_buffer()), ctl.length, ctl.trbs);
    }

    Device* const dev = device(daddr);

    if (dev == nullptr)
    {
        return false;
    }

    settle(*dev);
    Endpoint& ep = dev->endpoints[dci_of(ep_addr)];
    ep.length = buflen;
    return xhci::queue_normal(dev->slot, dci_of(ep_addr), xhci::dma_address(buffer), buflen, ep.trb);
}

bool hcd_edpt_abort_xfer(uint8_t /*rhport*/, uint8_t dev_addr, uint8_t ep_addr)
{
    Locked locked;
    Device* const dev = device(dev_addr);

    if (dev == nullptr || (ep_addr & 0x0FU) == 0U)
    {
        return false;
    }

    Endpoint& ep = dev->endpoints[dci_of(ep_addr)];
    const bool queued = ep.trb != 0U;
    ep.trb = 0U;
    return xhci::stop_endpoint(dev->slot, dci_of(ep_addr)) && queued;
}

bool hcd_edpt_clear_stall(uint8_t /*rhport*/, uint8_t dev_addr, uint8_t ep_addr)
{
    Locked locked;
    Device* const dev = device(dev_addr);

    if (dev == nullptr)
    {
        return false;
    }

    if ((ep_addr & 0x0FU) == 0U)
    {
        dev->ep0_halted = !xhci::reset_endpoint(dev->slot, 1U);
        return !dev->ep0_halted;
    }

    return xhci::reset_endpoint(dev->slot, dci_of(ep_addr));
}

// The radio host's isochronous API (ehci_iso.h) on the xHCI.  Full-speed
// endpoints only, one packet per frame, as on the EHCI boards.
int ehci_iso_open(uint8_t daddr, uint8_t ep_addr, uint16_t max_packet, ehci_iso_cb_t cb, void* ctx)
{
    Locked locked;
    Device* const dev = device(daddr);

    if (dev == nullptr || cb == nullptr || max_packet == 0U || max_packet > EHCI_ISO_PACKET_MAX || dev->speed == xhci::Speed::high)
    {
        return -1;
    }

    unsigned sid = 0;

    while (sid < iso_streams && iso[sid].open)
    {
        ++sid;
    }

    if (sid == iso_streams)
    {
        return -1;
    }

    const bool in = (ep_addr & 0x80U) != 0U;
    const std::uint8_t dci = dci_of(ep_addr);
    const xhci::EndpointConfig config{dci, in ? xhci::EndpointType::iso_in : xhci::EndpointType::iso_out, max_packet, 0U, iso_interval_1ms};

    if (!xhci::configure_endpoint(dev->slot, config))
    {
        hal::console::print("USBH: xHCI: address %u iso endpoint 0x%02x not configured\r\n", daddr, ep_addr);
        return -1;
    }

    IsoStream& s = iso[sid];
    s = IsoStream{};
    s.in = in;
    s.daddr = daddr;
    s.slot = dev->slot;
    s.dci = dci;
    s.max_packet = max_packet;
    s.cb = cb;
    s.ctx = ctx;
    s.open = true;
    dev->endpoints[dci] = Endpoint{ep_addr, 0U, 0U, static_cast<std::uint8_t>(sid + 1U)};

    for (unsigned i = 0; i < iso_ring; ++i)
    {
        iso_arm(s, sid, i);
    }

    return static_cast<int>(sid);
}

void ehci_iso_close(int stream)
{
    if (stream < 0 || stream >= static_cast<int>(iso_streams))
    {
        return;
    }

    Locked locked;
    IsoStream& s = iso[stream];

    if (!s.open)
    {
        return;
    }

    s.open = false;
    static_cast<void>(xhci::stop_endpoint(s.slot, s.dci));
    static_cast<void>(xhci::drop_endpoint(s.slot, s.dci));

    if (Device* const dev = device(s.daddr); dev != nullptr && dev->slot == s.slot)
    {
        dev->endpoints[s.dci] = Endpoint{};
    }
}

void ehci_iso_close_device(uint8_t daddr)
{
    for (unsigned sid = 0; sid < iso_streams; ++sid)
    {
        if (iso[sid].open && iso[sid].daddr == daddr)
        {
            ehci_iso_close(static_cast<int>(sid));
        }
    }
}

void ehci_iso_stats_get(int stream, ehci_iso_stats_t* stats)
{
    if (stats == nullptr)
    {
        return;
    }

    *stats = (stream >= 0 && stream < static_cast<int>(iso_streams)) ? iso[stream].stats : ehci_iso_stats_t{};
}

} // extern "C"
