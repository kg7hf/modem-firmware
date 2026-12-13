/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The radio's control: radio-control-full's driver for the bound model
 * (IcomCiv or YaesuFt817) and ChannelControl (externals/radio-control-full,
 * shared with modem-terminal) over the radio's USB host serial port.  The C
 * side, for radio_link.c; radio_civ.hpp is the C++ side, for the radio
 * service.  The names keep "civ" from when CI-V was the only protocol.
 *
 * radio_link.c binds a fresh driver and ChannelControl to the control port
 * on every connection, before the port is opened, and drops them when the
 * port goes.  Everything here except xRadioCivState() runs on the radio
 * service's task, the one owner of the control port.
 */

#ifndef RADIO_CIV_H
#define RADIO_CIV_H

#include <stdbool.h>
#include <stdint.h>

#include "radio_control.h"
#include "radio_select_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A control port is about to open: a fresh driver over pxLink for the plan's
 * model (CI-V with the controller at E0, or Yaesu CAT), and a ChannelControl
 * over it that switches the radio's antenna tuner when the plan says so.
 * Its state is "disconnected" until the first successful force-unkey.
 * False, and nothing bound, if the driver refused the plan's choices. */
bool xRadioCivBind( const RadioLink_t * pxLink,
                    const RadioBindPlan_t * pxPlan );

/* The control port went away: whatever the radio was doing is unknowable,
 * and the next connection starts with a force-unkey of a fresh driver.
 * Until then every operation fails "not connected". */
void vRadioCivLinkLost( void );

/* TX OFF unconditionally, then RX confirmed by read-back: the start-up
 * unkey of every connection. */
RadioStatus_t xRadioCivForceUnkey( void );

/* The selected VFO's frequency. */
RadioStatus_t xRadioCivReadFrequency( uint32_t * pulHertz );

/* The software TX limit: true once a transmission has outlasted it. */
bool xRadioCivTransmitExpired( void );

/* The limit was reached: unkey with RX confirmed, then back to the scan's
 * receive arrangement. */
RadioStatus_t xRadioCivEndExpiredTransmission( void );

/* The radio's state, as last seen by the service.  Any task. */
RadioState_t xRadioCivState( void );

#ifdef __cplusplus
}
#endif

#endif /* RADIO_CIV_H */
