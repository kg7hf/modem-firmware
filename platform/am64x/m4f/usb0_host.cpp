/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// hal::usb on the SK-AM64's M4F: USB0 as the radio's USB host, an xHCI
// (Cadence USBSS) that the M4F polls: USB0's interrupt has no wire to the
// M4F (its interrupt lines reach only the GIC and the R5F cores' VIMs).
//
// Bring-up, after TI's SDK (source/usb/cdn/soc/am64x_am243x usb_init.c,
// usb_wrapper.c, usbss_functions.c) in its host branch:
//
//   - R5FSS0-0 powers USB0 through TI-SCI (device 161) before it starts the
//     M4F (r5f/m4f_start.cpp, the hand-off block's usb_powered).
//   - USB0_CLKSEL (MAIN CTRL_MMR) picks HFOSC0, 25 MHz, for the USB2 PHY.
//   - USB0_DRVVBUS (ball E19, PADCONFIG170) in mode 0: the controller then
//     switches the SK's 5 V for the Type-A port (SK guide 2.3.3.10).
//   - The wrapper (USBSS_CMN), with the controller held in reset: the PHY's
//     reference is 25 MHz, VBUS comes through the board's divider, the mode
//     strap says host, and the controller is USB 2.0 only (the radio is
//     full speed; SERDES0 stays off).  Then the reset is released and the
//     DRD block reports ready and XHC_READY.
//   - The xHCI itself: halt check, HCRESET, then power to every port.
//
// Addresses are the M4F's, through its RAT (m4f_registers.hpp).

#include "hal/usb.hpp"

#include <cstdint>

#include "hal/console.hpp"
#include "hal/time.hpp"
#include "m4f_handoff.hpp"
#include "m4f_registers.hpp"
#include "usb0_host.hpp"

namespace
{

using m4f::reg;
using m4f::soc;

// MAIN CTRL_MMR0 (partition 2) and the MAIN pads (partition 1).
constexpr std::uintptr_t ctrl_mmr = 0xC300'0000U;                    // SoC 0x43000000 through the RAT's third window
constexpr std::uintptr_t usb0_clksel = ctrl_mmr + 0x8190U;         // [0] 0 = HFOSC0
constexpr std::uintptr_t ctrl_partition2_kick = ctrl_mmr + 0x9008U;
constexpr std::uintptr_t pad_kick = soc(0x000F'5008U);
constexpr std::uintptr_t pad_drvvbus = soc(0x000F'42A8U);          // PADCONFIG170, ball E19
constexpr std::uint32_t pad_out_mode0 = (1U << 14U) | (1U << 16U); // schmitt, no pull, mode 0

// USB0's wrapper (USBSS_CMN) and controller window.
constexpr std::uintptr_t usbss = soc(0x0F90'0000U);
constexpr std::uintptr_t usbss_w1 = usbss + 0x04U;
constexpr std::uintptr_t usbss_static_config = usbss + 0x08U;
constexpr std::uint32_t w1_pwrup_rst_n = 1U << 0U;
constexpr std::uint32_t w1_modestrap_sel = 1U << 9U;
constexpr std::uint32_t w1_modestrap_mask = 3U << 17U;
constexpr std::uint32_t w1_modestrap_host = 1U << 17U;
constexpr std::uint32_t w1_usb2_only = 1U << 19U;
constexpr std::uint32_t static_vbus_sel_mask = 3U << 1U;
constexpr std::uint32_t static_vbus_divider = 1U << 1U;            // the board divides VBUS by 3
constexpr std::uint32_t static_pll_ref_mask = 0xFU << 5U;
constexpr std::uint32_t static_pll_ref_25mhz = 6U << 5U;

constexpr std::uintptr_t controller = soc(0x0F40'0000U);
constexpr std::uintptr_t drd_otgsts = controller + 0x14U;
constexpr std::uintptr_t drd_sessvalid_dbnc = controller + 0x64U;
constexpr std::uint32_t otgsts_nrdy = 1U << 11U;
constexpr std::uint32_t otgsts_xhc_ready = 1U << 26U;
constexpr std::uint32_t otgsts_strap_mask = 7U << 12U;

constexpr std::uintptr_t xhci = controller + 0x1'0000U;

constexpr std::uint64_t ready_timeout_us = 100'000U;

[[nodiscard]] bool wait_for(const std::uintptr_t address, const std::uint32_t mask, const std::uint32_t value) noexcept
{
    const std::uint64_t until = hal::time::now_us() + ready_timeout_us;

    while ((reg(address) & mask) != value)
    {
        if (hal::time::now_us() > until)
        {
            return false;
        }
    }

    return true;
}

[[nodiscard]] const char* wrapper_up() noexcept
{
    m4f::unlock_partition(ctrl_partition2_kick);
    reg(usb0_clksel) = 0U;
    m4f::unlock_partition(pad_kick);
    reg(pad_drvvbus) = pad_out_mode0;

    reg(usbss_w1) = reg(usbss_w1) & ~w1_pwrup_rst_n; // the controller in reset while it is configured
    reg(usbss_static_config) = (reg(usbss_static_config) & ~(static_vbus_sel_mask | static_pll_ref_mask)) | static_vbus_divider | static_pll_ref_25mhz;
    reg(usbss_w1) = (reg(usbss_w1) & ~w1_modestrap_mask) | w1_modestrap_host | w1_modestrap_sel | w1_usb2_only;
    reg(usbss_w1) = reg(usbss_w1) | w1_pwrup_rst_n;
    reg(drd_sessvalid_dbnc) = 0x000A'0002U; // TI's value

    if (!wait_for(drd_otgsts, otgsts_nrdy, 0U))
    {
        return "the controller stayed not ready";
    }

    if (!wait_for(drd_otgsts, otgsts_xhc_ready, otgsts_xhc_ready))
    {
        return "the xHCI never reported ready (host strap)";
    }

    return nullptr;
}

bool prepared = false;

} // namespace

namespace usb0
{

Xhci registers() noexcept
{
    const std::uint32_t caps = reg(xhci);
    const auto cap_length = static_cast<std::uint8_t>(caps & 0xFFU);
    return {xhci, xhci + cap_length, xhci + (reg(xhci + 0x18U) & ~0x1FU), xhci + (reg(xhci + 0x14U) & ~0x3U)};
}

} // namespace usb0

namespace hal::usb
{

bool prepare(const Port port) noexcept
{
    if (port != Port::host)
    {
        return false; // the SK's PC link is a UART (pc_link_uart.cpp)
    }

    if (prepared)
    {
        return true;
    }

    if (m4f_handoff::block().usb_powered == 0U)
    {
        console::write("  USB0    not powered (TI-SCI): no USB host\r\n");
        return false;
    }

    if (const char* const failed = wrapper_up(); failed != nullptr)
    {
        console::print("  USB0    %s (OTGSTS 0x%08x)\r\n", failed, static_cast<unsigned>(reg(drd_otgsts)));
        return false;
    }

    const usb0::Xhci x = usb0::registers();
    const std::uint32_t caps = reg(x.capability);
    const std::uint32_t hcsparams1 = reg(x.capability + 0x04U);
    const std::uint32_t hcsparams2 = reg(x.capability + 0x08U);
    const std::uint32_t hccparams1 = reg(x.capability + 0x10U);
    const unsigned ports = hcsparams1 >> 24U;
    const unsigned scratchpads = ((hcsparams2 >> 21U) & 0x1FU) << 5U | (hcsparams2 >> 27U);

    // Reset the host controller from halted.
    reg(x.operational) = reg(x.operational) & ~1U; // USBCMD.RS

    if (!wait_for(x.operational + 0x04U, 1U, 1U)) // USBSTS.HCH
    {
        console::write("  USB0    the xHCI did not halt\r\n");
        return false;
    }

    reg(x.operational) = 2U; // USBCMD.HCRST

    if (!wait_for(x.operational, 2U, 0U) || !wait_for(x.operational + 0x04U, 1U << 11U, 0U)) // HCRST, then USBSTS.CNR
    {
        console::write("  USB0    the xHCI reset did not finish\r\n");
        return false;
    }

    // Port power (the controller drives USB0_DRVVBUS): PORTSC.PP, keeping the
    // change bits (write 1 to clear) as they are.
    for (unsigned n = 0; n < ports; ++n)
    {
        const std::uintptr_t portsc = x.operational + 0x400U + 0x10U * n;
        reg(portsc) = (reg(portsc) & usb0::portsc_preserve) | usb0::portsc_pp;
    }

    console::print("  USB0    xHCI %x.%02x host, USB 2.0 only: %u ports, %u slots, %u interrupters, %u scratchpad pages, %u-byte contexts, page %u, OTGSTS 0x%08x\r\n",
                   static_cast<unsigned>(caps >> 24U), static_cast<unsigned>((caps >> 16U) & 0xFFU), ports, static_cast<unsigned>(hcsparams1 & 0xFFU),
                   static_cast<unsigned>((hcsparams1 >> 8U) & 0x7FFU), scratchpads, (hccparams1 & 4U) != 0U ? 64U : 32U,
                   static_cast<unsigned>((reg(x.operational + 0x08U) & 0xFFFFU) << 12U), static_cast<unsigned>(reg(drd_otgsts)));

    for (unsigned n = 0; n < ports; ++n)
    {
        const std::uint32_t portsc = reg(x.operational + 0x400U + 0x10U * n);
        console::print("  USB0    port %u: PORTSC 0x%08x, %s, power %s\r\n", n + 1U, static_cast<unsigned>(portsc),
                       (portsc & 1U) != 0U ? "a device" : "no device", (portsc & usb0::portsc_pp) != 0U ? "on" : "off");
    }

    prepared = true;
    return true;
}

} // namespace hal::usb
