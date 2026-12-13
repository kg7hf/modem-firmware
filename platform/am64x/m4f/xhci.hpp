/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// A small xHCI core for USB0 on the M4F: one interrupter polled, a command
// ring, one transfer ring per endpoint, 32-byte contexts.  TinyUSB's host
// driver (hcd_xhci.cpp) sits on it.
//
// Memory: everything the controller reads or writes is in MSRAM
// 0x70140000 - 0x7017FFFF (unused by the FreeRTOS images), at the same
// address for the M4F (its RAT maps MSRAM 1:1) and for the controller's
// DMA: the 32 scratchpad pages first, then the DCBAA, the rings and the
// contexts.  The M4F has no cache, so a barrier before each doorbell is all
// the ordering needed.
//
// Transfers are queued and complete through events: poll() hands each to
// the Handler.  Commands wait for their completion (bounded), dispatching
// any other event to the Handler meanwhile.  The caller serializes every
// call (hcd_xhci.cpp holds one lock around them).

#pragma once

#include <cstddef>
#include <cstdint>

namespace xhci
{

// Completion codes (xHCI 6.4.5).
inline constexpr std::uint8_t success = 1U;
inline constexpr std::uint8_t stall = 6U;
inline constexpr std::uint8_t short_packet = 13U;

enum class Speed : std::uint8_t // the Protocol Speed IDs of a USB 2.0 port
{
    none = 0,
    full = 1,
    low = 2,
    high = 3,
};

// Endpoint context types (xHCI 6.2.3).
enum class EndpointType : std::uint8_t
{
    iso_out = 1,
    bulk_out = 2,
    interrupt_out = 3,
    control = 4,
    iso_in = 5,
    bulk_in = 6,
    interrupt_in = 7,
};

class Handler
{
public:
    // A Transfer Event: its slot, endpoint (DCI), completion code, the
    // residual bytes of the TRB it reports, and that TRB's address.
    virtual void on_transfer(std::uint8_t slot, std::uint8_t dci, std::uint8_t code, std::uint32_t residual, std::uintptr_t trb) noexcept = 0;
    // A Port Status Change Event (1-based port).
    virtual void on_port(unsigned port) noexcept = 0;

protected:
    ~Handler() = default;
};

// Bring the controller to running: DCBAA, scratchpad, command ring, event
// ring, MaxSlotsEn, RS.  After hal::usb::prepare(Port::host).
[[nodiscard]] bool start(Handler& handler) noexcept;

// Every pending event to the Handler.
void poll() noexcept;

// The USB 2.0 root port (from the Supported Protocol capability), 1-based.
[[nodiscard]] unsigned usb2_port() noexcept;

[[nodiscard]] std::uint32_t portsc(unsigned port) noexcept;
// Write-1-to-clear the given change bits (PORTSC 17-23).
void clear_port_changes(unsigned port, std::uint32_t changes) noexcept;
void port_reset_start(unsigned port) noexcept;
// Wait (bounded) for the reset to finish; the speed once enabled.
[[nodiscard]] Speed port_reset_finish(unsigned port) noexcept;
[[nodiscard]] std::uint32_t microframe() noexcept;

inline constexpr std::uint32_t port_connect = 1U << 0U;
inline constexpr std::uint32_t port_enabled = 1U << 1U;
inline constexpr std::uint32_t change_connect = 1U << 17U;
inline constexpr std::uint32_t change_reset = 1U << 21U;
inline constexpr std::uint32_t changes_but_reset = 0x00DE'0000U; // CSC PEC WRC OCC PLC CEC

[[nodiscard]] constexpr Speed port_speed(const std::uint32_t portsc_value) noexcept
{
    return static_cast<Speed>((portsc_value >> 10U) & 0xFU);
}

// Slots.
[[nodiscard]] std::uint8_t enable_slot() noexcept;
void disable_slot(std::uint8_t slot) noexcept;

struct Attach
{
    unsigned root_port;
    Speed speed;
    std::uint32_t route;      // route string (hubs), 0 on the root port
    std::uint8_t tt_slot;     // FS/LS behind an HS hub: the TT's hub slot and port
    std::uint8_t tt_port;
    bool multi_tt;            // that hub has one TT per port
    std::uint16_t ep0_max_packet;
};

// Address Device.  block_set_address: the slot goes to Default and EP0
// talks to address 0.
[[nodiscard]] bool address_device(std::uint8_t slot, const Attach& attach, bool block_set_address) noexcept;
[[nodiscard]] bool set_ep0_max_packet(std::uint8_t slot, std::uint16_t max_packet) noexcept;
// A hub's slot fields: Hub, MTT, Number of Ports, TT Think Time.
[[nodiscard]] bool set_hub(std::uint8_t slot, std::uint8_t ports, bool multi_tt, std::uint8_t think_time) noexcept;
[[nodiscard]] std::uint8_t device_address(std::uint8_t slot) noexcept;

struct EndpointConfig
{
    std::uint8_t dci;            // 2 x endpoint number + IN
    EndpointType type;
    std::uint16_t max_packet;
    std::uint8_t max_burst;      // additional transactions per microframe (HS periodic)
    std::uint8_t interval;       // the context's Interval: 2^interval x 125 us
};

[[nodiscard]] bool configure_endpoint(std::uint8_t slot, const EndpointConfig& config) noexcept;
[[nodiscard]] bool drop_endpoint(std::uint8_t slot, std::uint8_t dci) noexcept;
// After a stall: Reset Endpoint, then the dequeue pointer to the enqueue.
[[nodiscard]] bool reset_endpoint(std::uint8_t slot, std::uint8_t dci) noexcept;
// Abort what is queued: Stop Endpoint, then the dequeue pointer.
[[nodiscard]] bool stop_endpoint(std::uint8_t slot, std::uint8_t dci) noexcept;

// Queue a control transfer on EP0 (setup, optional data, status with IOC);
// the data stage's and status stage's TRB addresses for matching events.
struct ControlTrbs
{
    std::uintptr_t data;
    std::uintptr_t status;
};

[[nodiscard]] bool queue_control(std::uint8_t slot, const std::uint8_t setup[8], std::uintptr_t data, std::uint16_t length, ControlTrbs& trbs) noexcept;
// Queue a Normal TD (bulk or interrupt, IOC + ISP); its last TRB's address.
[[nodiscard]] bool queue_normal(std::uint8_t slot, std::uint8_t dci, std::uintptr_t data, std::uint32_t length, std::uintptr_t& last_trb) noexcept;

// Queue one isochronous TD (one packet, Start Isoch ASAP: the next service
// interval after the previous TD, IOC; ISP for IN); its TRB's address.
[[nodiscard]] bool queue_isoch(std::uint8_t slot, std::uint8_t dci, std::uintptr_t data, std::uint16_t length, bool in, std::uintptr_t& trb) noexcept;

// Completion codes an isochronous stream sees besides success.
inline constexpr std::uint8_t ring_underrun = 14U;
inline constexpr std::uint8_t ring_overrun = 15U;
inline constexpr std::uint8_t missed_service = 23U;

// A DMA-visible scratch buffer for control data (4 KiB).
[[nodiscard]] std::uint8_t* control_buffer() noexcept;
inline constexpr std::size_t control_buffer_bytes = 4096U;

// The controller's address for an M4F address (its own RAMs appear at SoC
// 0x05000000 and 0x05040000; MSRAM is 1:1).
[[nodiscard]] std::uintptr_t dma_address(const void* pointer) noexcept;

} // namespace xhci
