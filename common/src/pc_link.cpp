/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The PC link's one attachment point (link/pc_link.hpp).

#include "link/pc_link.hpp"

namespace pc_link
{

namespace
{

const Link* provider = nullptr;

} // namespace

void attach(const Link& link) noexcept
{
    provider = &link;
}

const Link* attached() noexcept
{
    return provider;
}

} // namespace pc_link
