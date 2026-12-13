/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// hal::usb on the i.MX RT1176 M4: USB_OTG1 (device to the PC, the EVK's
// J20) and USB_OTG2 (host to the radio, the connector labelled 18, through
// an OTG adapter). Both are ChipIdea controllers with their own PHY. On the
// EVK each port's VBUS switch follows its ID net; for the host port the
// board drives that net low (board::enable_host_vbus), since adapters that
// leave ID floating are common (two tried here did).
//
// For each port this turns on the USB clock gate, starts the PHY's 480 MHz
// PLL from the 24 MHz crystal (the SDK's CLOCK_EnableUsbhsNPhyPllClock),
// powers the PHY and sets its high-speed drive trim (TinyUSB's i.MX RT
// board set-up), then sets the controller's interrupt priority. The
// interrupt handlers hand straight to TinyUSB.

#include "hal/usb.hpp"

#include <cstdint>

#include "FreeRTOS.h"
#include "board.hpp"
#include "tusb.h"

extern "C"
{
#include "chip.h"
#include "m4_log.h"
}

namespace
{

// The controllers' interrupts call FreeRTOS FromISR functions, so their
// priority must be numerically at or above the kernel's syscall ceiling.
constexpr std::uint32_t irq_priority = configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY + 1U;

constexpr std::uint32_t usb_clock_gate = 115U;       // CCM LPCG "USB"
constexpr std::uint32_t phy_pll_div_24mhz = 3U;      // PLL_DIV_SEL: x20 from 24 MHz
constexpr std::uint32_t pll_lock_polls = 1'000'000U; // well over the PLL's lock time

bool usb_clock_on() noexcept
{
    if ((CCM->LPCG[usb_clock_gate].DIRECT & CCM_LPCG_DIRECT_ON_MASK) == 0U)
    {
        CCM->LPCG[usb_clock_gate].DIRECT = CCM_LPCG_DIRECT_ON(1U);
        __DSB();
        __ISB();
    }

    for (std::uint32_t poll = 0U; poll < pll_lock_polls; ++poll)
    {
        if ((CCM->LPCG[usb_clock_gate].STATUS0 & CCM_LPCG_STATUS0_ON_MASK) != 0U)
        {
            return true;
        }
    }

    return false;
}

bool start_phy(USBPHY_Type* const phy) noexcept
{
    phy->CTRL_CLR = USBPHY_CTRL_CLR_SFTRST_MASK;
    phy->PLL_SIC_SET = USBPHY_PLL_SIC_PLL_POWER(1U) | USBPHY_PLL_SIC_PLL_REG_ENABLE_MASK;
    phy->PLL_SIC = (phy->PLL_SIC & ~USBPHY_PLL_SIC_PLL_DIV_SEL_MASK) | USBPHY_PLL_SIC_PLL_DIV_SEL(phy_pll_div_24mhz);
    phy->PLL_SIC_CLR = USBPHY_PLL_SIC_PLL_BYPASS_MASK;
    phy->PLL_SIC_SET = USBPHY_PLL_SIC_PLL_EN_USB_CLKS_MASK;
    phy->CTRL_CLR = USBPHY_CTRL_CLR_CLKGATE_MASK;

    bool locked = false;

    for (std::uint32_t poll = 0U; poll < pll_lock_polls && !locked; ++poll)
    {
        locked = (phy->PLL_SIC & USBPHY_PLL_SIC_PLL_LOCK_MASK) != 0U;
    }

    if (!locked)
    {
        return false;
    }

    // Low-speed devices, directly and behind a full-speed hub.
    phy->CTRL_SET = USBPHY_CTRL_SET_ENUTMILEVEL2_MASK | USBPHY_CTRL_SET_ENUTMILEVEL3_MASK;
    phy->PWD = 0U;

    // The high-speed drivers' current trim and 45-ohm terminations.
    std::uint32_t tx = phy->TX;
    tx &= ~(USBPHY_TX_D_CAL_MASK | USBPHY_TX_TXCAL45DM_MASK | USBPHY_TX_TXCAL45DP_MASK);
    tx |= USBPHY_TX_D_CAL(0x0CU) | USBPHY_TX_TXCAL45DP(0x06U) | USBPHY_TX_TXCAL45DM(0x06U);
    phy->TX = tx;
    return true;
}

} // namespace

extern "C" void USB_OTG1_IRQHandler(void)
{
    tusb_int_handler(BOARD_TUD_RHPORT, true);
}

extern "C" void USB_OTG2_IRQHandler(void)
{
    tusb_int_handler(BOARD_TUH_RHPORT, true);
}

namespace hal::usb
{

bool prepare(const Port port) noexcept
{
    const bool device = port == Port::device;
    const char* const name = device ? "OTG1 (device)" : "OTG2 (host)";

    if (!usb_clock_on())
    {
        vM4LogPutString("M4 USB: the USB clock gate did not open; USB not started\r\n");
        return false;
    }

    if (!start_phy(device ? USBPHY1 : USBPHY2))
    {
        vM4LogPrintf("M4 USB: %s PHY PLL did not lock; that port not started\r\n", name);
        return false;
    }

    vM4LogPrintf("M4 USB: %s PHY up\r\n", name);
    NVIC_SetPriority(device ? USB_OTG1_IRQn : USB_OTG2_IRQn, irq_priority);

    if (!device)
    {
        board::enable_host_vbus();
    }
    return true;
}

} // namespace hal::usb
