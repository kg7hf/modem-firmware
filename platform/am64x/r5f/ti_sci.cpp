/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// TI-SCI over the DMSS secure proxy, polled (ti_sci.hpp).
//
// A thread's message buffer is at target data + thread * 0x1000; its first
// word is the proxy's own, so a message starts 4 bytes in.  Writing the
// buffer's last word sends a message; reading it frees a received one.
// The thread's real-time status word holds the count of messages (bits
// 7:0) and an error flag (bit 31).  (SDK csl_sec_proxy.c, sciclient.c.)

#include "ti_sci.hpp"

#include <cstddef>
#include <span>

#include "registers.hpp"

namespace ti_sci
{

namespace
{

using selftest::reg;

constexpr std::uintptr_t proxy_mmrs = 0x4825'0000U;      // DMASS0_SEC_PROXY_MMRS
constexpr std::uintptr_t proxy_config = proxy_mmrs + 0x04U;
constexpr std::uintptr_t proxy_rt = 0x4A60'0000U;        // DMASS0_SEC_PROXY_RT
constexpr std::uintptr_t proxy_data = 0x4D00'0000U;      // DMASS0_SEC_PROXY_SRC_TARGET_DATA
constexpr std::uintptr_t thread_stride = 0x1000U;
constexpr std::uintptr_t reserved_bytes = 4U;

constexpr std::uint8_t host = 36U;       // TISCI_HOST_ID_MAIN_0_R5_1 (non-secure)
constexpr std::uint32_t tx_thread = 3U;  // MAIN_0_R5_1 write, low priority
constexpr std::uint32_t rx_thread = 2U;  // MAIN_0_R5_1 read, response

constexpr std::uint32_t status_count_mask = 0xFFU;
constexpr std::uint32_t status_error = 1U << 31U;

constexpr std::uint16_t msg_version = 0x0002U;
constexpr std::uint16_t msg_set_freq = 0x010CU;
constexpr std::uint16_t msg_get_freq = 0x010EU;
constexpr std::uint16_t msg_set_device = 0x0200U;
constexpr std::uint16_t msg_set_device_resets = 0x0202U;
constexpr std::uint16_t msg_proc_request = 0xC000U;
constexpr std::uint16_t msg_proc_release = 0xC001U;
constexpr std::uint16_t msg_proc_set_config = 0xC100U;
constexpr std::uint32_t flag_aop = 1U << 1U;   // request: acknowledge on process
constexpr std::uint32_t flag_ack = 1U << 1U;   // response: acknowledged

constexpr std::uint32_t poll_limit = 50'000'000U;

std::uint8_t sequence = 0;

// Read a register for its side effect (in C++ a volatile reference cast to
// void is not read).
void touch(const std::uintptr_t address) noexcept
{
    [[maybe_unused]] const std::uint32_t value = reg(address);
}

[[nodiscard]] std::uintptr_t data(const std::uint32_t thread) noexcept
{
    return proxy_data + thread * thread_stride + reserved_bytes;
}

[[nodiscard]] std::uint32_t status(const std::uint32_t thread) noexcept
{
    return reg(proxy_rt + thread * thread_stride);
}

// The message buffer's usable size: the proxy's message size less its own word.
[[nodiscard]] std::uint32_t message_bytes() noexcept
{
    return selftest::field(reg(proxy_config), 31U, 16U) - reserved_bytes;
}

// Send request (header included) and receive the response into response
// (header included).  The header's sequence, host and flags are filled in.
[[nodiscard]] bool transact(const std::span<std::uint8_t> request, const std::span<std::uint8_t> response) noexcept
{
    const std::uint32_t capacity = message_bytes();

    if (request.size() > capacity || response.size() > capacity || request.size() < 8U || response.size() < 8U)
    {
        return false;
    }

    if (((status(tx_thread) | status(rx_thread)) & status_error) != 0U)
    {
        return false;
    }

    // Free any stale responses so the next one is ours.
    for (std::uint32_t stale = status(rx_thread) & status_count_mask; stale > 0U; --stale)
    {
        touch(data(rx_thread) + capacity - 4U);
    }

    ++sequence;
    request[2] = host;
    request[3] = sequence;
    request[4] = static_cast<std::uint8_t>(flag_aop);
    request[5] = 0U;
    request[6] = 0U;
    request[7] = 0U;

    std::uint32_t polls = 0;

    while ((status(tx_thread) & status_count_mask) == 0U) // room to send
    {
        if (++polls == poll_limit)
        {
            return false;
        }
    }

    const std::uintptr_t out = data(tx_thread);

    for (std::size_t i = 0; i < request.size(); i += 4U)
    {
        std::uint32_t word = 0;

        for (std::size_t b = 0; b < 4U && i + b < request.size(); ++b)
        {
            word |= static_cast<std::uint32_t>(request[i + b]) << (8U * b);
        }

        reg(out + i) = word;
    }

    if (request.size() <= capacity - 4U)
    {
        reg(out + capacity - 4U) = 0U; // the last word: send
    }

    polls = 0;

    while ((status(rx_thread) & status_count_mask) == 0U)
    {
        if (++polls == poll_limit)
        {
            return false;
        }
    }

    const std::uintptr_t in = data(rx_thread);

    for (std::size_t i = 0; i < response.size(); i += 4U)
    {
        const std::uint32_t word = reg(in + i);

        for (std::size_t b = 0; b < 4U && i + b < response.size(); ++b)
        {
            response[i + b] = static_cast<std::uint8_t>(word >> (8U * b));
        }
    }

    if (response.size() <= capacity - 4U)
    {
        touch(in + capacity - 4U); // the last word: free the message
    }

    const std::uint32_t flags = static_cast<std::uint32_t>(response[4]) | (static_cast<std::uint32_t>(response[5]) << 8U);
    return response[3] == sequence && (flags & flag_ack) != 0U;
}

void put_type(const std::span<std::uint8_t> message, const std::uint16_t type) noexcept
{
    message[0] = static_cast<std::uint8_t>(type);
    message[1] = static_cast<std::uint8_t>(type >> 8U);
}

void put32(const std::span<std::uint8_t> message, const std::size_t at, const std::uint32_t value) noexcept
{
    for (std::size_t b = 0; b < 4U; ++b)
    {
        message[at + b] = static_cast<std::uint8_t>(value >> (8U * b));
    }
}

void put64(const std::span<std::uint8_t> message, const std::size_t at, const std::uint64_t value) noexcept
{
    put32(message, at, static_cast<std::uint32_t>(value));
    put32(message, at + 4U, static_cast<std::uint32_t>(value >> 32U));
}

[[nodiscard]] std::uint64_t get64(const std::span<const std::uint8_t> message, const std::size_t at) noexcept
{
    std::uint64_t value = 0;

    for (std::size_t b = 0; b < 8U; ++b)
    {
        value |= static_cast<std::uint64_t>(message[at + b]) << (8U * b);
    }

    return value;
}

// A clock ID below 255 goes in the 8-bit field, a larger one in clk32 with
// the 8-bit field at 255.
void put_clock(const std::span<std::uint8_t> message, const std::size_t at, const std::uint32_t clock) noexcept
{
    message[at] = clock < 255U ? static_cast<std::uint8_t>(clock) : 255U;
    put32(message, at + 1U, clock < 255U ? 0U : clock);
}

} // namespace

std::optional<Version> version() noexcept
{
    std::array<std::uint8_t, 8> request{};
    std::array<std::uint8_t, 8 + 32 + 2 + 4> response{};
    put_type(request, msg_version);

    if (!transact(request, response))
    {
        return std::nullopt;
    }

    Version v{};

    for (std::size_t i = 0; i < 32U; ++i)
    {
        v.description[i] = static_cast<char>(response[8U + i]);
    }

    v.description[32] = '\0';
    v.version = static_cast<std::uint16_t>(response[40] | (response[41] << 8U));
    v.abi_major = response[42];
    v.abi_minor = response[43];
    v.sub_version = response[44];
    v.patch_version = response[45];
    return v;
}

std::optional<std::uint64_t> get_freq(const ClockId id) noexcept
{
    std::array<std::uint8_t, 8 + 4 + 1 + 4> request{};
    std::array<std::uint8_t, 8 + 8> response{};
    put_type(request, msg_get_freq);
    put32(request, 8U, id.device);
    put_clock(request, 12U, id.clock);

    if (!transact(request, response))
    {
        return std::nullopt;
    }

    return get64(response, 8U);
}

bool set_freq(const ClockId id, const std::uint64_t hz) noexcept
{
    std::array<std::uint8_t, 8 + 4 + 8 + 8 + 8 + 1 + 4> request{};
    std::array<std::uint8_t, 8> response{};
    put_type(request, msg_set_freq);
    put32(request, 8U, id.device);
    put64(request, 12U, hz); // min
    put64(request, 20U, hz); // target
    put64(request, 28U, hz); // max
    put_clock(request, 36U, id.clock);
    return transact(request, response);
}

bool set_device(const std::uint32_t device, const DeviceState state) noexcept
{
    std::array<std::uint8_t, 8 + 4 + 4 + 1> request{};
    std::array<std::uint8_t, 8> response{};
    put_type(request, msg_set_device);
    put32(request, 8U, device);
    request[16] = static_cast<std::uint8_t>(state);
    return transact(request, response);
}

bool set_device_resets(const std::uint32_t device, const std::uint32_t resets) noexcept
{
    std::array<std::uint8_t, 8 + 4 + 4> request{};
    std::array<std::uint8_t, 8> response{};
    put_type(request, msg_set_device_resets);
    put32(request, 8U, device);
    put32(request, 12U, resets);
    return transact(request, response);
}

bool proc_request(const std::uint8_t processor) noexcept
{
    std::array<std::uint8_t, 8 + 1> request{};
    std::array<std::uint8_t, 8> response{};
    put_type(request, msg_proc_request);
    request[8] = processor;
    return transact(request, response);
}

bool proc_release(const std::uint8_t processor) noexcept
{
    std::array<std::uint8_t, 8 + 1> request{};
    std::array<std::uint8_t, 8> response{};
    put_type(request, msg_proc_release);
    request[8] = processor;
    return transact(request, response);
}

std::optional<ProcStatus> proc_get_status(const std::uint8_t processor) noexcept
{
    std::array<std::uint8_t, 8 + 1> request{};
    std::array<std::uint8_t, 8 + 1 + 4 * 5> response{};
    put_type(request, 0xC400U);
    request[8] = processor;

    if (!transact(request, response))
    {
        return std::nullopt;
    }

    auto get32 = [&](const std::size_t at) noexcept {
        return static_cast<std::uint32_t>(response[at]) | (static_cast<std::uint32_t>(response[at + 1U]) << 8U) |
               (static_cast<std::uint32_t>(response[at + 2U]) << 16U) | (static_cast<std::uint32_t>(response[at + 3U]) << 24U);
    };
    return ProcStatus{get32(17U), get32(21U), get32(25U)};
}

bool proc_set_boot_vector(const std::uint8_t processor, const std::uint32_t vector) noexcept
{
    std::array<std::uint8_t, 8 + 1 + 4 + 4 + 4 + 4> request{};
    std::array<std::uint8_t, 8> response{};
    put_type(request, msg_proc_set_config);
    request[8] = processor;
    put32(request, 9U, vector); // bootvector_lo; hi and the config flags stay 0
    return transact(request, response);
}

} // namespace ti_sci
