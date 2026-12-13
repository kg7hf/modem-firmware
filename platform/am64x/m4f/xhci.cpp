/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The xHCI core for USB0 on the M4F (xhci.hpp).  Register and structure
// layouts: the xHCI 1.x specification (sections 4 to 6); TRB types and
// completion codes as named there.

#include "xhci.hpp"

#include <cstddef>
#include <cstdint>

#include "hal/time.hpp"
#include "m4f_registers.hpp"
#include "usb0_host.hpp"

namespace
{

using m4f::reg;

// MSRAM for the controller (xhci.hpp).  0x70172000 - 0x7017FFFF is TinyUSB's
// DMA section (am64x_m4f.ld, .usb_dma).
constexpr std::uintptr_t scratch_pages = 0x7014'0000U;           // 32 x 4 KiB
constexpr unsigned scratch_page_count = 32U;
constexpr std::uintptr_t structures = 0x7016'0000U;
constexpr std::uintptr_t dcbaa = structures + 0x0000U;           // 1 + max_slots entries
constexpr std::uintptr_t scratch_array = structures + 0x0400U;
constexpr std::uintptr_t erst = structures + 0x0600U;
constexpr std::uintptr_t command_ring = structures + 0x0800U;    // 64 TRBs
constexpr std::uintptr_t event_ring = structures + 0x1000U;      // 256 TRBs
constexpr std::uintptr_t input_context = structures + 0x2000U;   // 33 x 32 bytes
constexpr std::uintptr_t device_contexts = structures + 0x2800U; // 1 KiB per slot
constexpr std::uintptr_t transfer_rings = structures + 0x8000U;  // 1 KiB per ring
constexpr std::uintptr_t control_data = structures + 0x1'0000U;  // 4 KiB

constexpr unsigned max_slots = 16U;
constexpr unsigned ring_pool = 32U;
constexpr unsigned endpoints = 32U; // DCI 0..31
constexpr unsigned command_trbs = 64U;
constexpr unsigned event_trbs = 256U;
constexpr unsigned transfer_trbs = 64U;
constexpr unsigned context_bytes = 32U;

// TRB types.
constexpr std::uint32_t trb_normal = 1U;
constexpr std::uint32_t trb_setup = 2U;
constexpr std::uint32_t trb_data = 3U;
constexpr std::uint32_t trb_status = 4U;
constexpr std::uint32_t trb_isoch = 5U;
constexpr std::uint32_t trb_link = 6U;
constexpr std::uint32_t trb_enable_slot = 9U;
constexpr std::uint32_t trb_disable_slot = 10U;
constexpr std::uint32_t trb_address_device = 11U;
constexpr std::uint32_t trb_configure_endpoint = 12U;
constexpr std::uint32_t trb_evaluate_context = 13U;
constexpr std::uint32_t trb_reset_endpoint = 14U;
constexpr std::uint32_t trb_stop_endpoint = 15U;
constexpr std::uint32_t trb_set_dequeue = 16U;
constexpr std::uint32_t event_transfer = 32U;
constexpr std::uint32_t event_command = 33U;
constexpr std::uint32_t event_port = 34U;

constexpr std::uint32_t trb_cycle = 1U << 0U;
constexpr std::uint32_t trb_toggle = 1U << 1U; // link TRB: toggle cycle
constexpr std::uint32_t trb_isp = 1U << 2U;    // interrupt on short packet
constexpr std::uint32_t trb_ioc = 1U << 5U;
constexpr std::uint32_t trb_idt = 1U << 6U;    // immediate data
constexpr std::uint32_t trb_dir_in = 1U << 16U;

constexpr std::uint64_t command_timeout_us = 500'000U;
constexpr std::uint64_t reset_timeout_us = 100'000U;

struct Trb
{
    std::uint32_t p0;
    std::uint32_t p1;
    std::uint32_t status;
    std::uint32_t control;
};

[[nodiscard]] volatile Trb& trb_at(const std::uintptr_t address) noexcept
{
    return *reinterpret_cast<volatile Trb*>(address);
}

[[nodiscard]] constexpr std::uint32_t type_of(const std::uint32_t control) noexcept
{
    return (control >> 10U) & 0x3FU;
}

[[nodiscard]] constexpr std::uint32_t slot_field(const std::uint8_t slot) noexcept
{
    return static_cast<std::uint32_t>(slot) << 24U;
}

[[nodiscard]] constexpr std::uint32_t dci_field(const std::uint8_t dci) noexcept
{
    return static_cast<std::uint32_t>(dci) << 16U;
}

void barrier() noexcept
{
    asm volatile("dsb" : : : "memory");
}

void zero(const std::uintptr_t address, const std::size_t bytes) noexcept
{
    for (std::size_t offset = 0; offset < bytes; offset += 4U)
    {
        reg(address + offset) = 0U;
    }
}

void write64(const std::uintptr_t address, const std::uintptr_t value) noexcept
{
    reg(address) = static_cast<std::uint32_t>(value);
    reg(address + 4U) = 0U;
}

// A producer ring: the last TRB links back to the first.
struct Ring
{
    std::uintptr_t base = 0;
    unsigned count = 0;
    unsigned enqueue = 0;
    bool cycle = true;
    bool in_use = false;

    void init(const std::uintptr_t at, const unsigned trbs) noexcept
    {
        base = at;
        count = trbs;
        enqueue = 0;
        cycle = true;
        zero(base, trbs * sizeof(Trb));
        volatile Trb& link = trb_at(base + (count - 1U) * sizeof(Trb));
        link.p0 = static_cast<std::uint32_t>(base);
        link.control = (trb_link << 10U) | trb_toggle; // its cycle bit is set when reached
    }

    [[nodiscard]] std::uintptr_t dequeue_pointer() const noexcept
    {
        return (base + enqueue * sizeof(Trb)) | (cycle ? 1U : 0U);
    }

    // Queue one TRB (its cycle bit last); its address.
    std::uintptr_t push(const std::uint32_t p0, const std::uint32_t p1, const std::uint32_t status, const std::uint32_t control) noexcept
    {
        const std::uintptr_t at = base + enqueue * sizeof(Trb);
        volatile Trb& trb = trb_at(at);
        trb.p0 = p0;
        trb.p1 = p1;
        trb.status = status;
        barrier();
        trb.control = (control & ~trb_cycle) | (cycle ? trb_cycle : 0U);

        if (++enqueue == count - 1U)
        {
            volatile Trb& link = trb_at(base + enqueue * sizeof(Trb));
            barrier();
            link.control = (trb_link << 10U) | trb_toggle | (cycle ? trb_cycle : 0U);
            enqueue = 0;
            cycle = !cycle;
        }

        return at;
    }
};

struct State
{
    usb0::Xhci regs{};
    xhci::Handler* handler = nullptr;
    Ring commands;
    unsigned event_dequeue = 0;
    bool event_cycle = true;
    Ring rings[ring_pool];
    std::uint8_t ring_of[max_slots + 1U][endpoints]{}; // ring index + 1
    bool running = false;
};

State state;

[[nodiscard]] std::uintptr_t portsc_at(const unsigned port) noexcept
{
    return state.regs.operational + 0x400U + 0x10U * (port - 1U);
}

[[nodiscard]] std::uintptr_t interrupter0() noexcept
{
    return state.regs.runtime + 0x20U;
}

[[nodiscard]] std::uintptr_t output_context(const std::uint8_t slot) noexcept
{
    return device_contexts + (slot - 1U) * 0x400U;
}

[[nodiscard]] std::uintptr_t input_slot() noexcept
{
    return input_context + context_bytes;
}

[[nodiscard]] std::uintptr_t input_endpoint(const unsigned dci) noexcept
{
    return input_context + context_bytes * (dci + 1U);
}

[[nodiscard]] bool valid_slot(const std::uint8_t slot) noexcept
{
    return slot != 0U && slot <= max_slots;
}

[[nodiscard]] Ring* ring(const std::uint8_t slot, const std::uint8_t dci) noexcept
{
    if (!valid_slot(slot) || dci >= endpoints || state.ring_of[slot][dci] == 0U)
    {
        return nullptr;
    }

    return &state.rings[state.ring_of[slot][dci] - 1U];
}

[[nodiscard]] Ring* allocate_ring(const std::uint8_t slot, const std::uint8_t dci) noexcept
{
    if (Ring* const existing = ring(slot, dci); existing != nullptr)
    {
        existing->init(existing->base, transfer_trbs);
        return existing;
    }

    for (unsigned i = 0; i < ring_pool; ++i)
    {
        if (!state.rings[i].in_use)
        {
            Ring& fresh = state.rings[i];
            fresh.init(transfer_rings + i * transfer_trbs * sizeof(Trb), transfer_trbs);
            fresh.in_use = true;
            state.ring_of[slot][dci] = static_cast<std::uint8_t>(i + 1U);
            return &fresh;
        }
    }

    return nullptr;
}

void free_ring(const std::uint8_t slot, const std::uint8_t dci) noexcept
{
    if (Ring* const used = ring(slot, dci); used != nullptr)
    {
        used->in_use = false;
        state.ring_of[slot][dci] = 0U;
    }
}

// The next event, if one is there; consumes it.
[[nodiscard]] bool next_event(Trb& out) noexcept
{
    const volatile Trb& event = trb_at(event_ring + state.event_dequeue * sizeof(Trb));
    const std::uint32_t control = event.control;

    if (((control & trb_cycle) != 0U) != state.event_cycle)
    {
        return false;
    }

    out = {event.p0, event.p1, event.status, control};

    if (++state.event_dequeue == event_trbs)
    {
        state.event_dequeue = 0;
        state.event_cycle = !state.event_cycle;
    }

    // How far software has read; clear Event Handler Busy.
    reg(interrupter0() + 0x18U) = static_cast<std::uint32_t>(event_ring + state.event_dequeue * sizeof(Trb)) | (1U << 3U);
    reg(interrupter0() + 0x1CU) = 0U;
    return true;
}

void dispatch(const Trb& event) noexcept
{
    if (state.handler == nullptr)
    {
        return;
    }

    switch (type_of(event.control))
    {
    case event_transfer:
        state.handler->on_transfer(static_cast<std::uint8_t>(event.control >> 24U), static_cast<std::uint8_t>((event.control >> 16U) & 0x1FU),
                                   static_cast<std::uint8_t>(event.status >> 24U), event.status & 0xFF'FFFFU, event.p0);
        break;

    case event_port:
        state.handler->on_port(event.p0 >> 24U);
        break;

    default: // a late command completion, MFINDEX wrap, host controller events
        break;
    }
}

// Queue a command and wait for its completion, dispatching other events.
[[nodiscard]] bool command(const std::uint32_t p0, const std::uint32_t p1, const std::uint32_t control, Trb& completion) noexcept
{
    const std::uintptr_t at = state.commands.push(p0, p1, 0U, control);
    barrier();
    reg(state.regs.doorbells) = 0U;
    const std::uint64_t until = hal::time::now_us() + command_timeout_us;

    while (hal::time::now_us() < until)
    {
        Trb event{};

        if (!next_event(event))
        {
            continue;
        }

        if (type_of(event.control) == event_command && event.p0 == static_cast<std::uint32_t>(at))
        {
            completion = event;
            return (event.status >> 24U) == xhci::success;
        }

        dispatch(event);
    }

    completion = {};
    return false;
}

[[nodiscard]] bool command(const std::uint32_t p0, const std::uint32_t control) noexcept
{
    Trb completion{};
    return command(p0, 0U, control, completion);
}

[[nodiscard]] bool set_dequeue(const std::uint8_t slot, const std::uint8_t dci) noexcept
{
    const Ring* const used = ring(slot, dci);
    return used != nullptr &&
           command(static_cast<std::uint32_t>(used->dequeue_pointer()), (trb_set_dequeue << 10U) | slot_field(slot) | dci_field(dci));
}

// The input context's slot context: a copy of the device's, to change.
void copy_slot_context(const std::uint8_t slot) noexcept
{
    for (unsigned word = 0; word < 4U; ++word)
    {
        reg(input_slot() + 4U * word) = reg(output_context(slot) + 4U * word);
    }

    reg(input_slot() + 12U) = 0U; // device address and slot state are the controller's
}

} // namespace

namespace xhci
{

bool start(Handler& handler) noexcept
{
    state.handler = &handler;

    if (state.running)
    {
        return true;
    }

    state.regs = usb0::registers();
    const usb0::Xhci& x = state.regs;

    zero(structures, control_data - structures);
    zero(scratch_pages, scratch_page_count * 4096U);

    for (unsigned i = 0; i < scratch_page_count; ++i)
    {
        write64(scratch_array + 8U * i, scratch_pages + 4096U * i);
    }

    write64(dcbaa, scratch_array);           // entry 0: the scratchpad buffer array
    reg(x.operational + 0x38U) = max_slots;  // CONFIG.MaxSlotsEn
    write64(x.operational + 0x30U, dcbaa);   // DCBAAP

    state.commands.init(command_ring, command_trbs);
    write64(x.operational + 0x18U, command_ring | 1U); // CRCR, RCS = 1

    reg(erst + 0x0U) = static_cast<std::uint32_t>(event_ring);
    reg(erst + 0x4U) = 0U;
    reg(erst + 0x8U) = event_trbs;
    reg(erst + 0xCU) = 0U;
    state.event_dequeue = 0;
    state.event_cycle = true;
    reg(interrupter0() + 0x08U) = 1U;            // ERSTSZ
    write64(interrupter0() + 0x18U, event_ring); // ERDP
    write64(interrupter0() + 0x10U, erst);       // ERSTBA, last
    reg(interrupter0() + 0x00U) = 0U;            // IMAN: polled, no interrupt

    reg(x.operational) = 1U; // USBCMD.RS
    const std::uint64_t until = hal::time::now_us() + command_timeout_us;

    while ((reg(x.operational + 0x04U) & 1U) != 0U) // USBSTS.HCH
    {
        if (hal::time::now_us() > until)
        {
            return false;
        }
    }

    state.running = true;
    return true;
}

void poll() noexcept
{
    Trb event{};

    while (next_event(event))
    {
        dispatch(event);
    }
}

unsigned usb2_port() noexcept
{
    const std::uint32_t hccparams1 = reg(state.regs.capability + 0x10U);
    std::uintptr_t cap = state.regs.capability + ((hccparams1 >> 16U) << 2U);

    for (unsigned guard = 0; guard < 32U; ++guard)
    {
        const std::uint32_t head = reg(cap);

        if ((head & 0xFFU) == 2U && (head >> 24U) == 2U) // Supported Protocol, USB 2
        {
            return reg(cap + 8U) & 0xFFU;
        }

        const std::uint32_t next = (head >> 8U) & 0xFFU;

        if (next == 0U)
        {
            break;
        }

        cap += next << 2U;
    }

    return 1U;
}

std::uint32_t portsc(const unsigned port) noexcept
{
    return reg(portsc_at(port));
}

void clear_port_changes(const unsigned port, const std::uint32_t changes) noexcept
{
    reg(portsc_at(port)) = (reg(portsc_at(port)) & usb0::portsc_preserve) | changes;
}

void port_reset_start(const unsigned port) noexcept
{
    reg(portsc_at(port)) = (reg(portsc_at(port)) & usb0::portsc_preserve) | (1U << 4U); // PR
}

Speed port_reset_finish(const unsigned port) noexcept
{
    const std::uint64_t until = hal::time::now_us() + reset_timeout_us;

    while ((reg(portsc_at(port)) & change_reset) == 0U)
    {
        if (hal::time::now_us() > until)
        {
            return Speed::none;
        }
    }

    const std::uint32_t value = reg(portsc_at(port));
    clear_port_changes(port, change_reset);
    return ((value & port_enabled) != 0U) ? port_speed(value) : Speed::none;
}

std::uint32_t microframe() noexcept
{
    return reg(state.regs.runtime) & 0x3FFFU; // MFINDEX
}

std::uint8_t enable_slot() noexcept
{
    Trb completion{};

    if (!command(0U, 0U, trb_enable_slot << 10U, completion))
    {
        return 0U;
    }

    const auto slot = static_cast<std::uint8_t>(completion.control >> 24U);
    return valid_slot(slot) ? slot : 0U;
}

void disable_slot(const std::uint8_t slot) noexcept
{
    if (!valid_slot(slot))
    {
        return;
    }

    static_cast<void>(command(0U, (trb_disable_slot << 10U) | slot_field(slot)));

    for (std::uint8_t dci = 0; dci < endpoints; ++dci)
    {
        free_ring(slot, dci);
    }

    write64(dcbaa + 8U * slot, 0U);
}

bool address_device(const std::uint8_t slot, const Attach& attach, const bool block_set_address) noexcept
{
    if (!valid_slot(slot))
    {
        return false;
    }

    const Ring* ep0 = ring(slot, 1U);

    if (ep0 == nullptr)
    {
        ep0 = allocate_ring(slot, 1U);

        if (ep0 == nullptr)
        {
            return false;
        }

        zero(output_context(slot), 0x400U);
        write64(dcbaa + 8U * slot, output_context(slot));
    }

    zero(input_context, context_bytes * 33U);
    reg(input_context + 4U) = 0x3U; // add: slot, EP0

    const bool needs_tt = attach.tt_slot != 0U && (attach.speed == Speed::full || attach.speed == Speed::low);
    reg(input_slot() + 0U) = (attach.route & 0xF'FFFFU) | (static_cast<std::uint32_t>(attach.speed) << 20U) |
                             ((needs_tt && attach.multi_tt) ? (1U << 25U) : 0U) | (1U << 27U);
    reg(input_slot() + 4U) = attach.root_port << 16U;
    reg(input_slot() + 8U) = needs_tt ? (attach.tt_slot | (static_cast<std::uint32_t>(attach.tt_port) << 8U)) : 0U;

    const std::uintptr_t ep = input_endpoint(1U);
    reg(ep + 4U) = (3U << 1U) | (static_cast<std::uint32_t>(EndpointType::control) << 3U) | (static_cast<std::uint32_t>(attach.ep0_max_packet) << 16U);
    reg(ep + 8U) = static_cast<std::uint32_t>(ep0->dequeue_pointer());
    reg(ep + 16U) = 8U; // average TRB length

    return command(static_cast<std::uint32_t>(input_context),
                   (trb_address_device << 10U) | slot_field(slot) | (block_set_address ? (1U << 9U) : 0U));
}

bool set_ep0_max_packet(const std::uint8_t slot, const std::uint16_t max_packet) noexcept
{
    zero(input_context, context_bytes * 33U);
    reg(input_context + 4U) = 0x2U; // add: EP0
    reg(input_endpoint(1U) + 4U) = (3U << 1U) | (static_cast<std::uint32_t>(EndpointType::control) << 3U) | (static_cast<std::uint32_t>(max_packet) << 16U);
    return command(static_cast<std::uint32_t>(input_context), (trb_evaluate_context << 10U) | slot_field(slot));
}

bool set_hub(const std::uint8_t slot, const std::uint8_t ports, const bool multi_tt, const std::uint8_t think_time) noexcept
{
    zero(input_context, context_bytes * 33U);
    reg(input_context + 4U) = 0x1U; // add: slot
    copy_slot_context(slot);
    reg(input_slot() + 0U) = (reg(input_slot() + 0U) & ~(1U << 25U)) | (1U << 26U) | (multi_tt ? (1U << 25U) : 0U);
    reg(input_slot() + 4U) = (reg(input_slot() + 4U) & 0x00FF'FFFFU) | (static_cast<std::uint32_t>(ports) << 24U);
    reg(input_slot() + 8U) = (reg(input_slot() + 8U) & ~(3U << 16U)) | (static_cast<std::uint32_t>(think_time & 3U) << 16U);

    if (command(static_cast<std::uint32_t>(input_context), (trb_configure_endpoint << 10U) | slot_field(slot)))
    {
        return true;
    }

    return command(static_cast<std::uint32_t>(input_context), (trb_evaluate_context << 10U) | slot_field(slot));
}

std::uint8_t device_address(const std::uint8_t slot) noexcept
{
    return valid_slot(slot) ? static_cast<std::uint8_t>(reg(output_context(slot) + 12U) & 0xFFU) : 0U;
}

bool configure_endpoint(const std::uint8_t slot, const EndpointConfig& config) noexcept
{
    if (!valid_slot(slot) || config.dci < 2U || config.dci >= endpoints)
    {
        return false;
    }

    const Ring* const used = allocate_ring(slot, config.dci);

    if (used == nullptr)
    {
        return false;
    }

    zero(input_context, context_bytes * 33U);
    reg(input_context + 4U) = 1U | (1U << config.dci); // add: slot, this endpoint
    copy_slot_context(slot);
    const std::uint32_t entries = (reg(input_slot()) >> 27U) & 0x1FU;

    if (config.dci > entries)
    {
        reg(input_slot()) = (reg(input_slot()) & 0x07FF'FFFFU) | (static_cast<std::uint32_t>(config.dci) << 27U);
    }

    const bool iso = config.type == EndpointType::iso_in || config.type == EndpointType::iso_out;
    const bool periodic = iso || config.type == EndpointType::interrupt_in || config.type == EndpointType::interrupt_out;
    const std::uint32_t esit = periodic ? static_cast<std::uint32_t>(config.max_packet) * (config.max_burst + 1U) : 0U;
    const std::uintptr_t ep = input_endpoint(config.dci);
    reg(ep + 0U) = periodic ? (static_cast<std::uint32_t>(config.interval) << 16U) : 0U;
    reg(ep + 4U) = (iso ? 0U : (3U << 1U)) | (static_cast<std::uint32_t>(config.type) << 3U) | (static_cast<std::uint32_t>(config.max_burst) << 8U) |
                   (static_cast<std::uint32_t>(config.max_packet) << 16U);
    reg(ep + 8U) = static_cast<std::uint32_t>(used->dequeue_pointer());
    reg(ep + 16U) = config.max_packet | ((esit & 0xFFFFU) << 16U); // average TRB length, max ESIT payload

    if (!command(static_cast<std::uint32_t>(input_context), (trb_configure_endpoint << 10U) | slot_field(slot)))
    {
        free_ring(slot, config.dci);
        return false;
    }

    return true;
}

bool drop_endpoint(const std::uint8_t slot, const std::uint8_t dci) noexcept
{
    if (ring(slot, dci) == nullptr)
    {
        return true;
    }

    zero(input_context, context_bytes * 33U);
    reg(input_context + 0U) = 1U << dci; // drop
    reg(input_context + 4U) = 1U;        // add: slot
    copy_slot_context(slot);
    const bool dropped = command(static_cast<std::uint32_t>(input_context), (trb_configure_endpoint << 10U) | slot_field(slot));
    free_ring(slot, dci);
    return dropped;
}

bool reset_endpoint(const std::uint8_t slot, const std::uint8_t dci) noexcept
{
    return ring(slot, dci) != nullptr && command(0U, (trb_reset_endpoint << 10U) | slot_field(slot) | dci_field(dci)) && set_dequeue(slot, dci);
}

bool stop_endpoint(const std::uint8_t slot, const std::uint8_t dci) noexcept
{
    return ring(slot, dci) != nullptr && command(0U, (trb_stop_endpoint << 10U) | slot_field(slot) | dci_field(dci)) && set_dequeue(slot, dci);
}

bool queue_control(const std::uint8_t slot, const std::uint8_t setup[8], const std::uintptr_t data, const std::uint16_t length, ControlTrbs& trbs) noexcept
{
    Ring* const ep0 = ring(slot, 1U);

    if (ep0 == nullptr)
    {
        return false;
    }

    const bool in = (setup[0] & 0x80U) != 0U;
    const std::uint32_t transfer_type = (length == 0U) ? 0U : (in ? 3U : 2U);
    const std::uint32_t low = setup[0] | (static_cast<std::uint32_t>(setup[1]) << 8U) | (static_cast<std::uint32_t>(setup[2]) << 16U) |
                              (static_cast<std::uint32_t>(setup[3]) << 24U);
    const std::uint32_t high = setup[4] | (static_cast<std::uint32_t>(setup[5]) << 8U) | (static_cast<std::uint32_t>(setup[6]) << 16U) |
                               (static_cast<std::uint32_t>(setup[7]) << 24U);

    ep0->push(low, high, 8U, (trb_setup << 10U) | trb_idt | (transfer_type << 16U));
    trbs.data = (length != 0U) ? ep0->push(static_cast<std::uint32_t>(data), 0U, length, (trb_data << 10U) | trb_isp | (in ? trb_dir_in : 0U)) : 0U;
    const bool status_in = length == 0U || !in;
    trbs.status = ep0->push(0U, 0U, 0U, (trb_status << 10U) | trb_ioc | (status_in ? trb_dir_in : 0U));
    barrier();
    reg(state.regs.doorbells + 4U * slot) = 1U; // EP0's DCI
    return true;
}

bool queue_normal(const std::uint8_t slot, const std::uint8_t dci, const std::uintptr_t data, const std::uint32_t length, std::uintptr_t& last_trb) noexcept
{
    Ring* const used = ring(slot, dci);

    // One TRB: a TRB's buffer may not cross a 64 KiB boundary (TinyUSB's DMA
    // section and the M4F's DRAM have none inside them).
    if (used == nullptr || length > 0xFFFFU || (length != 0U && (data >> 16U) != ((data + length - 1U) >> 16U)))
    {
        return false;
    }

    last_trb = used->push(static_cast<std::uint32_t>(data), 0U, length, (trb_normal << 10U) | trb_isp | trb_ioc);
    barrier();
    reg(state.regs.doorbells + 4U * slot) = dci;
    return true;
}

bool queue_isoch(const std::uint8_t slot, const std::uint8_t dci, const std::uintptr_t data, const std::uint16_t length, const bool in, std::uintptr_t& trb) noexcept
{
    Ring* const used = ring(slot, dci);

    if (used == nullptr || (length != 0U && (data >> 16U) != ((data + length - 1U) >> 16U)))
    {
        return false;
    }

    constexpr std::uint32_t start_asap = 1U << 31U; // SIA
    trb = used->push(static_cast<std::uint32_t>(data), 0U, length, (trb_isoch << 10U) | trb_ioc | (in ? trb_isp : 0U) | start_asap);
    barrier();
    reg(state.regs.doorbells + 4U * slot) = dci;
    return true;
}

std::uint8_t* control_buffer() noexcept
{
    return reinterpret_cast<std::uint8_t*>(control_data);
}

std::uintptr_t dma_address(const void* const pointer) noexcept
{
    const auto local = reinterpret_cast<std::uintptr_t>(pointer);

    if (local < 0x0003'0000U)
    {
        return 0x0500'0000U + local; // IRAM
    }

    if (local < 0x0004'0000U)
    {
        return 0x0504'0000U + (local - 0x0003'0000U); // DRAM
    }

    return local; // MSRAM, 1:1
}

} // namespace xhci
