/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The os-frameworks Board for every image: the supervisor's privileged
// primitives, on top of hal::time and hal::watchdog.
//
// BasicWatchdog calls these inside its gate (a kernel critical section), so
// each is short and bounded and calls nothing that waits.  record_critical()
// keeps the first critical fault in RAM; reporting it, and keeping it across
// a reset (to the SD card, later), happen outside the gate.

#pragma once

#include <cstdint>
#include <optional>

#include <osfw/supervision.hpp>

class FirmwareBoard final : public osfw::Board
{
public:
    explicit FirmwareBoard(osfw::Gate& gate) noexcept : mGate{gate} {}

    osfw::MonotonicTime now() noexcept override;
    bool watchdog_armed() noexcept override;
    osfw::FeedWindow feed_if_window_open(osfw::MonotonicTime now) noexcept override;
    void record_critical(const osfw::CriticalFault& entry) noexcept override;

    // Task context: the first critical fault, once, if one was recorded and
    // not yet taken; and how many records the supervisor made in all.
    [[nodiscard]] std::optional<osfw::CriticalFault> take_unreported() noexcept;
    [[nodiscard]] std::uint32_t record_count() noexcept;

private:
    osfw::Gate& mGate;
    std::optional<osfw::CriticalFault> mFirst{};
    bool mTaken = false;
    std::uint32_t mCount = 0;
};
