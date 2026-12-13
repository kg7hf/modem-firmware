/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// USB descriptors: one CDC ACM function to the PC ("STM32MP157 Modem").
//
// VID 0xCAFE is TinyUSB's development VID.  PID 0x4101 keeps this device
// apart from the RT1170 radio simulator on the same bench (PIDs
// 0x4011-0x4013).  A project-owned VID/PID is a later productisation step.
// The serial number is the chip's 96-bit unique ID (hal::system).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "tusb.h"

#include "hal/system.hpp"

namespace
{

constexpr std::uint16_t vendor_id = 0xCAFE;
constexpr std::uint16_t product_id = 0x4101;
constexpr std::uint16_t device_release = 0x0100;

enum Interface : std::uint8_t
{
    interface_cdc = 0,
    interface_cdc_data,
    interface_count
};

constexpr std::uint8_t endpoint_cdc_notify = 0x81;
constexpr std::uint8_t endpoint_cdc_out = 0x02;
constexpr std::uint8_t endpoint_cdc_in = 0x82;

constexpr std::size_t config_length = TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN;

constexpr tusb_desc_device_t device_descriptor = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC, // IAD, for the CDC pair
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = vendor_id,
    .idProduct = product_id,
    .bcdDevice = device_release,
    .iManufacturer = 0x01,
    .iProduct = 0x02,
    .iSerialNumber = 0x03,
    .bNumConfigurations = 0x01,
};

// Full-speed and high-speed configurations differ only in the bulk size.
constexpr std::array<std::uint8_t, config_length> config_full_speed = {
    TUD_CONFIG_DESCRIPTOR(1, interface_count, 0, config_length, 0x80, 100),
    TUD_CDC_DESCRIPTOR(interface_cdc, 4, endpoint_cdc_notify, 8, endpoint_cdc_out, endpoint_cdc_in, 64),
};

constexpr std::array<std::uint8_t, config_length> config_high_speed = {
    TUD_CONFIG_DESCRIPTOR(1, interface_count, 0, config_length, 0x80, 100),
    TUD_CDC_DESCRIPTOR(interface_cdc, 4, endpoint_cdc_notify, 8, endpoint_cdc_out, endpoint_cdc_in, 512),
};

constexpr tusb_desc_device_qualifier_t qualifier = {
    .bLength = sizeof(tusb_desc_device_qualifier_t),
    .bDescriptorType = TUSB_DESC_DEVICE_QUALIFIER,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .bNumConfigurations = 0x01,
    .bReserved = 0x00,
};

// String descriptor indexes 1, 2 and 4 (0 is the language list, 3 the
// serial number).
constexpr std::array<std::string_view, 5> strings = {
    "",                         // 0: language, handled below
    "STM32MP157 modem project", // 1: manufacturer
    "STM32MP157 Modem (DK1)",   // 2: product
    "",                         // 3: serial, from the chip's unique ID
    "Modem control CDC",        // 4: CDC interface
};

constexpr std::uint8_t string_index_language = 0;
constexpr std::uint8_t string_index_serial = 3;
constexpr std::uint16_t language_english_us = 0x0409;
constexpr std::size_t string_max_characters = 32;
constexpr std::string_view hex_digits = "0123456789ABCDEF";

// TinyUSB keeps the returned pointers until the transfer ends: these are
// filled per request, from the USB task only.
std::array<std::uint8_t, config_length> other_speed_config{};
std::array<std::uint16_t, string_max_characters + 1U> string_descriptor{};

// Unique ID as 24 hex digits, word by word, most significant nibble first.
std::size_t put_serial_number() noexcept
{
    std::size_t count = 0;

    for (const std::uint32_t word : hal::system::unique_id())
    {
        for (std::uint32_t shift = 32U; shift != 0U;)
        {
            shift -= 4U;
            string_descriptor[1U + count] = static_cast<std::uint16_t>(hex_digits[(word >> shift) & 0xFU]);
            count++;
        }
    }

    return count;
}

std::size_t put_string(const std::string_view text) noexcept
{
    const std::size_t count = std::min(text.size(), string_max_characters);

    for (std::size_t i = 0; i < count; i++)
    {
        string_descriptor[1U + i] = static_cast<std::uint16_t>(static_cast<unsigned char>(text[i]));
    }

    return count;
}

const std::array<std::uint8_t, config_length>& config_for_speed(const bool high_speed) noexcept
{
    return high_speed ? config_high_speed : config_full_speed;
}

} // namespace

// TinyUSB descriptor callbacks.

extern "C" std::uint8_t const* tud_descriptor_device_cb(void)
{
    return reinterpret_cast<const std::uint8_t*>(&device_descriptor);
}

extern "C" std::uint8_t const* tud_descriptor_configuration_cb(std::uint8_t /*index*/)
{
    return config_for_speed(tud_speed_get() == TUSB_SPEED_HIGH).data();
}

extern "C" std::uint8_t const* tud_descriptor_device_qualifier_cb(void)
{
    return reinterpret_cast<const std::uint8_t*>(&qualifier);
}

extern "C" std::uint8_t const* tud_descriptor_other_speed_configuration_cb(std::uint8_t /*index*/)
{
    // The other speed's configuration, retyped as an other-speed descriptor.
    other_speed_config = config_for_speed(tud_speed_get() != TUSB_SPEED_HIGH);
    other_speed_config[1] = TUSB_DESC_OTHER_SPEED_CONFIG;
    return other_speed_config.data();
}

extern "C" std::uint16_t const* tud_descriptor_string_cb(std::uint8_t index, std::uint16_t /*langid*/)
{
    std::size_t count = 0;

    if (index == string_index_language)
    {
        string_descriptor[1] = language_english_us;
        count = 1;
    }
    else if (index == string_index_serial)
    {
        count = put_serial_number();
    }
    else if (index < strings.size())
    {
        count = put_string(strings[index]);
    }
    else
    {
        return nullptr;
    }

    string_descriptor[0] = static_cast<std::uint16_t>((TUSB_DESC_STRING << 8U) | (2U * count + 2U));
    return string_descriptor.data();
}
