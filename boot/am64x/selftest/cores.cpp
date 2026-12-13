/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Starting the M4F and A53SS0-0 (cores.hpp).

#include "cores.hpp"

#include <cstddef>

#include "registers.hpp"
#include "ti_sci.hpp"

// The probe images (probe_images.S: .incbin of the build's binaries).
extern "C" const std::uint8_t m4f_probe_image[];
extern "C" const std::uint8_t m4f_probe_image_end[];
extern "C" const std::uint8_t a53_probe_image[];
extern "C" const std::uint8_t a53_probe_image_end[];

namespace cores
{

namespace
{

using selftest::reg;

// The M4F's RAMs and RAT as the SoC (and the R5F) sees them.
constexpr std::uintptr_t m4f_iram = 0x0500'0000U;
constexpr std::uint32_t m4f_iram_bytes = 192U * 1024U;
constexpr std::uintptr_t m4f_dram = 0x0504'0000U;      // the mailbox is its first bytes
constexpr std::uint32_t m4f_dram_bytes = 64U * 1024U;
constexpr std::uintptr_t m4f_rat = 0x05FF'0000U;
constexpr std::uint32_t m4f_device = 9U;               // TISCI_DEV_MCU_M4FSS0_CORE0

// RAT region 0: local 0x80000000 -> DDR 0x90000000, 2^28 bytes.
constexpr std::uintptr_t rat_ctrl0 = m4f_rat + 0x20U;
constexpr std::uintptr_t rat_base0 = m4f_rat + 0x24U;
constexpr std::uintptr_t rat_trans_l0 = m4f_rat + 0x28U;
constexpr std::uintptr_t rat_trans_u0 = m4f_rat + 0x2CU;
constexpr std::uint32_t rat_enable = 1U << 31U;

// The A53 probe's MSRAM (uncached in the R5F's MPU: r5f_mpu.cpp region 5).
constexpr std::uintptr_t a53_mailbox_address = 0x7015'0000U;
constexpr std::uintptr_t a53_image = 0x7016'0000U;
constexpr std::uint32_t a53_core0_device = 135U;       // TISCI_DEV_A53SS0_CORE_0

void fill(const std::uintptr_t address, const std::uint32_t bytes, const std::uint32_t value) noexcept
{
    for (std::uint32_t i = 0; i < bytes; i += 4U)
    {
        reg(address + i) = value;
    }
}

// Word copies: the targets are device or uncached memory on this side.
void copy(const std::uintptr_t to, const std::uint8_t* const from, const std::uint8_t* const end) noexcept
{
    const std::size_t bytes = static_cast<std::size_t>(end - from);

    for (std::size_t i = 0; i < bytes; i += 4U)
    {
        std::uint32_t word = 0;

        for (std::size_t b = 0; b < 4U && i + b < bytes; ++b)
        {
            word |= static_cast<std::uint32_t>(from[i + b]) << (8U * b);
        }

        reg(to + i) = word;
    }
}

} // namespace

Started start_m4f() noexcept
{
    if (!ti_sci::proc_request(ti_sci::proc_m4f))
    {
        return {false, "processor request"};
    }

    if (!ti_sci::set_device(m4f_device, ti_sci::DeviceState::auto_off) || !ti_sci::set_device_resets(m4f_device, 1U) ||
        !ti_sci::set_device(m4f_device, ti_sci::DeviceState::on))
    {
        return {false, "power on with the reset held"};
    }

    // Every RAM word written once (their ECC), then the image.
    fill(m4f_iram, m4f_iram_bytes, 0U);
    fill(m4f_dram, m4f_dram_bytes, 0U);
    copy(m4f_iram, m4f_probe_image, m4f_probe_image_end);

    reg(rat_ctrl0) = 0U;
    reg(rat_base0) = 0x8000'0000U;
    reg(rat_trans_l0) = 0x9000'0000U;
    reg(rat_trans_u0) = 0U;
    reg(rat_ctrl0) = rat_enable | 28U;

    if (!ti_sci::set_device_resets(m4f_device, 0U))
    {
        return {false, "reset release"};
    }

    if (!ti_sci::proc_release(ti_sci::proc_m4f))
    {
        return {false, "processor release"};
    }

    return {true, nullptr};
}

Started start_a53() noexcept
{
    if (!ti_sci::proc_request(ti_sci::proc_a53_0))
    {
        return {false, "processor request"};
    }

    if (!ti_sci::set_device(ti_sci::device_a53ss, ti_sci::DeviceState::on))
    {
        return {false, "cluster power on"};
    }

    fill(a53_mailbox_address, sizeof(probe::Mailbox), 0U);
    copy(a53_image, a53_probe_image, a53_probe_image_end);

    if (!ti_sci::proc_set_boot_vector(ti_sci::proc_a53_0, static_cast<std::uint32_t>(a53_image)))
    {
        return {false, "boot vector"};
    }

    if (!ti_sci::set_device(a53_core0_device, ti_sci::DeviceState::auto_off) ||
        !ti_sci::set_device(a53_core0_device, ti_sci::DeviceState::on))
    {
        return {false, "core power on"};
    }

    if (!ti_sci::proc_release(ti_sci::proc_a53_0))
    {
        return {false, "processor release"};
    }

    return {true, nullptr};
}

const volatile probe::Mailbox& m4f_mailbox() noexcept
{
    return *reinterpret_cast<const volatile probe::Mailbox*>(m4f_dram);
}

const volatile probe::Mailbox& a53_mailbox() noexcept
{
    return *reinterpret_cast<const volatile probe::Mailbox*>(a53_mailbox_address);
}

} // namespace cores
