/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// MIMXRT1170-EVK pins and LED, and hal::led.
//
// Pin routing per the EVK schematic: LPUART1 on GPIO_AD_24/25 (ALT0) to the
// debug probe's serial port, the user LED on GPIO_AD_04 (ALT10, GPIO9 pin 3),
// USB_OTG2_ID driven low on GPIO_AD_08 (ALT10, GPIO9 pin 7). Pad settings
// are left at their reset values.

#include "board.hpp"

#include <cstdint>

#include "hal/led.hpp"

extern "C"
{
#include "chip.h"
}

namespace
{

constexpr std::uint32_t iomuxc_clock_gate = 49; // CCM LPCG index
constexpr std::uint32_t gpio_clock_gate = 51;   // CCM LPCG index

constexpr std::uint32_t mux_alt0 = 0x0U;
constexpr std::uint32_t mux_gpio9 = 0xAU;       // ALT10 on a GPIO_AD pad: GPIO9
constexpr std::uint32_t mux_input_on = 1U << 4; // SION: input path forced on
constexpr std::uint32_t daisy_gpio_ad = 0U;     // LPUART1 TXD/RXD select the GPIO_AD pads

constexpr std::uint32_t led_pin = 3;     // GPIO9, on GPIO_AD_04
constexpr std::uint32_t otg2_id_pin = 7; // GPIO9, on GPIO_AD_08 (USB_OTG2_ID)

} // namespace

namespace board
{

void configure_console_pins() noexcept
{
    CCM->LPCG[iomuxc_clock_gate].DIRECT = CCM_LPCG_DIRECT_ON(1U);
    IOMUXC->SW_MUX_CTL_PAD[kIOMUXC_SW_MUX_CTL_PAD_GPIO_AD_24] = mux_alt0;
    IOMUXC->SW_MUX_CTL_PAD[kIOMUXC_SW_MUX_CTL_PAD_GPIO_AD_25] = mux_alt0 | mux_input_on;
    IOMUXC->SELECT_INPUT[kIOMUXC_LPUART1_LPUART_TXD_SELECT_INPUT] = daisy_gpio_ad;
    IOMUXC->SELECT_INPUT[kIOMUXC_LPUART1_LPUART_RXD_SELECT_INPUT] = daisy_gpio_ad;
}

void init_led() noexcept
{
    CCM->LPCG[iomuxc_clock_gate].DIRECT = CCM_LPCG_DIRECT_ON(1U);
    CCM->LPCG[gpio_clock_gate].DIRECT = CCM_LPCG_DIRECT_ON(1U);
    IOMUXC->SW_MUX_CTL_PAD[kIOMUXC_SW_MUX_CTL_PAD_GPIO_AD_04] = mux_gpio9;
    GPIO9->DR_CLEAR = 1U << led_pin;
    GPIO9->GDIR |= 1U << led_pin;
}

// The port's VBUS switch (U18, NX5P3090) is enabled when USB_OTG2_ID is low:
// the net's 10k pull-up (R850) otherwise turns Q2 on, which holds the
// switch's EN low (schematic sheet 20). The net is the connector's ID pin
// (through R158) and the pad GPIO_AD_08 (through R1814). An OTG adapter
// should ground ID; driving the pad low gives the radio its 5 V with any
// adapter. (USB_OTG2_PWR's own path to EN, R160, is not fitted.)
void enable_host_vbus() noexcept
{
    CCM->LPCG[iomuxc_clock_gate].DIRECT = CCM_LPCG_DIRECT_ON(1U);
    CCM->LPCG[gpio_clock_gate].DIRECT = CCM_LPCG_DIRECT_ON(1U);
    IOMUXC->SW_MUX_CTL_PAD[kIOMUXC_SW_MUX_CTL_PAD_GPIO_AD_08] = mux_gpio9;
    GPIO9->DR_CLEAR = 1U << otg2_id_pin;
    GPIO9->GDIR |= 1U << otg2_id_pin;
}

} // namespace board

namespace hal::led
{

void set(const bool on) noexcept
{
    if (on)
    {
        GPIO9->DR_SET = 1U << led_pin;
    }
    else
    {
        GPIO9->DR_CLEAR = 1U << led_pin;
    }
}

void toggle() noexcept
{
    GPIO9->DR_TOGGLE = 1U << led_pin;
}

} // namespace hal::led
