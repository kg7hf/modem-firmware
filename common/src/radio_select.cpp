/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The radio select's one attachment point (link/radio_select.hpp).

#include "link/radio_select.hpp"

namespace radio_select
{

namespace
{

const Selector* provider = nullptr;

} // namespace

void attach(const Selector& selector) noexcept
{
    provider = &selector;
}

const Selector* attached() noexcept
{
    return provider;
}

} // namespace radio_select
