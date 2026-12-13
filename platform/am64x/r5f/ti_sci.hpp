/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// TI-SCI for the bare-metal self-test: messages to TI's system firmware
// (SYSFW, on the device manager core), which owns the AM64x's clocks,
// power and cores.
//
// The transport is the DMSS secure proxy, polled: R5FSS0-0's non-secure
// host (36, MAIN_0_R5_1) sends on thread 3 and receives on thread 2, the
// threads TI's board configuration gives it (SDK sciclient_fmwSecureProxyMap.c,
// tisci_sec_proxy.h).  Message layouts: the SDK's tisci headers.

#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace ti_sci
{

// Device and clock IDs (SDK tisci_devices.h, tisci_clocks.h for the AM64x).
struct ClockId
{
    std::uint32_t device;
    std::uint32_t clock;
};

inline constexpr ClockId m4f{9U, 1U};         // MCU_M4FSS0_CORE0, VBUS_CLK
inline constexpr ClockId r5f0_0{121U, 0U};    // R5FSS0_CORE0, CPU_CLK
inline constexpr ClockId r5f0_1{122U, 0U};
inline constexpr ClockId r5f1_0{123U, 0U};
inline constexpr ClockId r5f1_1{124U, 0U};
inline constexpr ClockId a53_0{135U, 0U};     // A53SS0_CORE_0, COREPAC_ARM_CLK
inline constexpr ClockId a53_1{136U, 0U};
inline constexpr ClockId ddr{138U, 0U};       // DDR16SS0, DDRSS_DDR_PLL_CLK
inline constexpr ClockId ospi{75U, 6U};       // FSS0_OSPI_0, OSPI_RCLK_CLK
inline constexpr ClockId gtc{61U, 0U};        // GTC0, GTC_CLK

struct Version
{
    std::array<char, 33> description; // NUL-terminated
    std::uint16_t version;
    std::uint8_t abi_major;
    std::uint8_t abi_minor;
    std::uint8_t sub_version;
    std::uint8_t patch_version;
};

// TISCI_MSG_VERSION.
[[nodiscard]] std::optional<Version> version() noexcept;

// TISCI_MSG_GET_FREQ: the clock's rate in Hz.
[[nodiscard]] std::optional<std::uint64_t> get_freq(ClockId id) noexcept;

// TISCI_MSG_SET_FREQ with min = target = max (as TI's bootloader sets core
// clocks): true when the firmware acknowledged.
[[nodiscard]] bool set_freq(ClockId id, std::uint64_t hz) noexcept;

// Devices and processors, for starting the other cores (the sequences of
// TI's bootloader, SDK bootloader_soc.c).  Each returns true when the
// firmware acknowledged.
inline constexpr std::uint32_t device_a53ss = 137U;   // A53SS0, the cluster
inline constexpr std::uint8_t proc_a53_0 = 0x20U;      // SCICLIENT_PROCID_A53_CL0_C0
inline constexpr std::uint8_t proc_m4f = 0x18U;        // SCICLIENT_PROCID_MCU_M4FSS0_C0

enum class DeviceState : std::uint8_t
{
    auto_off = 0U,
    on = 2U,
};

[[nodiscard]] bool set_device(std::uint32_t device, DeviceState state) noexcept;        // TISCI_MSG_SET_DEVICE
[[nodiscard]] bool set_device_resets(std::uint32_t device, std::uint32_t resets) noexcept; // TISCI_MSG_SET_DEVICE_RESETS
[[nodiscard]] bool proc_request(std::uint8_t processor) noexcept;                      // TISCI_MSG_PROC_REQUEST
[[nodiscard]] bool proc_release(std::uint8_t processor) noexcept;                      // TISCI_MSG_PROC_RELEASE
[[nodiscard]] bool proc_set_boot_vector(std::uint8_t processor, std::uint32_t vector) noexcept; // TISCI_MSG_PROC_SET_CONFIG

inline constexpr std::uint8_t proc_r5f_cluster0 = 0x01U;   // SCICLIENT_PROCID_R5_CL0_C0
inline constexpr std::uint8_t proc_r5f_cluster1 = 0x06U;   // SCICLIENT_PROCID_R5_CL1_C0
inline constexpr std::uint32_t config_r5_lockstep = 0x100U;      // config_flags_1
inline constexpr std::uint32_t status_r5_singlecore_only = 0x200U; // status_flags_1

struct ProcStatus
{
    std::uint32_t config_flags;
    std::uint32_t control_flags;
    std::uint32_t status_flags;
};

// TISCI_MSG_PROC_GET_STATUS.
[[nodiscard]] std::optional<ProcStatus> proc_get_status(std::uint8_t processor) noexcept;

} // namespace ti_sci
