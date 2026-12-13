/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The radio tuner's one attachment point (link/radio_tuner.hpp).

#include "link/radio_tuner.hpp"

namespace radio_tuner
{

namespace
{

const Tuner* provider = nullptr;

} // namespace

void attach(const Tuner& tuner) noexcept
{
    provider = &tuner;
}

const Tuner* attached() noexcept
{
    return provider;
}

} // namespace radio_tuner
