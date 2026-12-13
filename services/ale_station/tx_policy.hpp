/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Why the station may not transmit (Inhibit, ALE1 v1.0 section 4), in its two
// parts.
//
// The policy part is what the operator and the controller have decided: the
// Settings record, the TX preference, a failed save that latched TX off and a
// controller-loss hold. It changes only when one of them acts.
//
// The readiness part is the transmit path: the modem core's renderer and the
// radio's audio OUT. It comes and goes by itself, for a moment after every
// transmission among other times.
//
// The endpoint publishes both as one reason (Endpoint::tx_inhibit()). The
// station's own automatic transmissions are told the policy part alone
// (Station::set_tx_permitted()), and wait for the path themselves, so a path
// that is briefly not ready is never read as TX switched off.
#pragma once

#include <cstdint>

#include "settings.hpp"
#include "station.hpp"

namespace ale_station
{

namespace inhibit
{
inline constexpr std::uint16_t permission_off = 1;
inline constexpr std::uint16_t save_failed_disable = 9;
} // namespace inhibit

// The policy part: none when TX is permitted. disable_latched is
// SetTransmitEnabled(false) not yet followed by a successful true, and
// save_failed is that the last write of the record failed.
[[nodiscard]] inline std::uint16_t tx_policy_inhibit(const settings::Record& active, const bool disable_latched, const bool save_failed, const Hold hold) noexcept
{
    if (!active.present())
    {
        return inhibit::station_unconfigured;
    }

    if (active.summary.loss_policy == 0U)
    {
        return inhibit::policy_unconfigured;
    }

    if (disable_latched && save_failed)
    {
        return inhibit::save_failed_disable;
    }

    if (!active.summary.tx_preference || disable_latched)
    {
        return inhibit::permission_off;
    }

    if (hold == Hold::controller_receive_only || hold == Hold::controller_stop)
    {
        return inhibit::controller_loss;
    }

    return inhibit::none;
}

// Both parts, as the Snapshot and a transmit command read them: the policy
// reason first, then the transmit path.
[[nodiscard]] inline std::uint16_t tx_inhibit(const std::uint16_t policy_inhibit, const bool transmit_ready) noexcept
{
    if (policy_inhibit != inhibit::none)
    {
        return policy_inhibit;
    }

    return transmit_ready ? inhibit::none : inhibit::output_not_ready;
}

} // namespace ale_station
