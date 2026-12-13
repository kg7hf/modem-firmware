/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The os-frameworks Board for every image (firmware_board.hpp).

#include "firmware_board.hpp"

#include "hal/time.hpp"
#include "hal/watchdog.hpp"

osfw::MonotonicTime FirmwareBoard::now() noexcept
{
    return {hal::time::now_us()};
}

bool FirmwareBoard::watchdog_armed() noexcept
{
    return hal::watchdog::running();
}

osfw::FeedWindow FirmwareBoard::feed_if_window_open(osfw::MonotonicTime /*now*/) noexcept
{
    // The watchdogs are set up with no early-feed window, so a feed is always
    // legal.
    if (!hal::watchdog::running())
    {
        return osfw::FeedWindow::failed;
    }

    hal::watchdog::feed();
    return osfw::FeedWindow::fed;
}

void FirmwareBoard::record_critical(const osfw::CriticalFault& entry) noexcept
{
    // Called inside the supervisor's gate.
    mCount++;

    if (!mFirst)
    {
        mFirst = entry;
    }
}

std::optional<osfw::CriticalFault> FirmwareBoard::take_unreported() noexcept
{
    // The same gate as record_critical(): read the record coherently.
    mGate.enter();
    std::optional<osfw::CriticalFault> fault;

    if (mFirst && !mTaken)
    {
        mTaken = true;
        fault = mFirst;
    }

    mGate.leave();
    return fault;
}

std::uint32_t FirmwareBoard::record_count() noexcept
{
    mGate.enter();
    const std::uint32_t count = mCount;
    mGate.leave();
    return count;
}
