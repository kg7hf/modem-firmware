/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Result vocabulary for fallible hal operations.
//
// A fallible operation returns hal::Result<T>: the value, or the reason it
// failed.  Check it before use.  The shape matches os-frameworks' Result so
// the two can meet without translation glue once the framework arrives.

#pragma once

#include <expected>

namespace hal
{

// Why a hal operation failed.  Platform detail (register values, codes) goes
// to the console where the failure happens; the caller gets the category.
enum class Error
{
    unavailable,   // the platform or board does not have this capability
    access_denied, // a protection unit or lock refused the access
    supply_failed, // a regulator or power switch did not come up
    copy_failed,   // an image did not reach its destination intact
    timeout,       // the hardware did not respond in its bound
    faulted,       // the device or core started, then faulted
};

template <typename T> using Result = std::expected<T, Error>;

} // namespace hal
