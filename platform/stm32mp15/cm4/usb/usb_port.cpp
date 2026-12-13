/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// hal::usb on the STM32MP15 M4: the OTG (DWC2, device to the PC on CN7)
// and the USBH (EHCI, host to the radio on the USB-A ports).
//
// The A7 powers and locks the USB PHY and clocks both controllers before it
// starts the M4 (m4_control.c), and says so in the hand-off block.  The
// interrupt handlers hand straight to TinyUSB.

#include "hal/usb.hpp"

#include <cstdint>

#include "FreeRTOS.h"
#include "tusb.h"

extern "C"
{
#include "m4_handoff.h"
#include "m4_log.h"
#include "memory_map.h"
#include "stm32mp1xx.h"
}

namespace
{

// Both controllers' interrupts call FreeRTOS FromISR functions, so their
// priority must be numerically at or above the kernel's syscall ceiling.
constexpr std::uint32_t irq_priority = configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY + 1U;

// DWC2 identification registers (not in ST's register struct).
constexpr std::uint32_t otg_gsnpsid_offset = 0x040U;
constexpr std::uint32_t otg_ghwcfg2_offset = 0x048U;

std::uint32_t otg_register(const std::uint32_t offset) noexcept
{
    return *reinterpret_cast<const volatile std::uint32_t*>(USBOTG_BASE + offset);
}

bool phy_ready() noexcept
{
    return reinterpret_cast<const M4Handoff_t*>(mmSHARED_M4)->usb_phy_ready == 1U;
}

} // namespace

extern "C" void OTG_IRQHandler(void)
{
    tusb_int_handler(BOARD_TUD_RHPORT, true);
}

extern "C" void USBH_EHCI_IRQHandler(void)
{
    tusb_int_handler(BOARD_TUH_RHPORT, true);
}

namespace hal::usb
{

bool prepare(const Port port) noexcept
{
    switch (port)
    {
    case Port::device:
        if (!phy_ready())
        {
            vM4LogPutString("M4 USB: the A7 did not prepare the USB PHY; USB not started\r\n");
            return false;
        }

        vM4LogPrintf("M4 USB: OTG core id 0x%08x, hwcfg2 0x%08x\r\n", static_cast<unsigned>(otg_register(otg_gsnpsid_offset)), static_cast<unsigned>(otg_register(otg_ghwcfg2_offset)));
        NVIC_SetPriority(OTG_IRQn, irq_priority);
        return true;

    case Port::host:
        NVIC_SetPriority(USBH_EHCI_IRQn, irq_priority);
        return true;
    }

    return false;
}

} // namespace hal::usb
