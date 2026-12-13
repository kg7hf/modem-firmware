/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The radio service's side of the radio select (link/radio_select.hpp): the
 * catalog of radios this firmware drives, the setup in force, and the
 * binding radio_link.c made under it.  radio_link.c (the radio service's
 * task) asks here how to bind a serial device and reports what it did; the
 * control role hands over setups and reads the binding through the
 * attached radio_select::Selector.
 */

#ifndef RADIO_SELECT_SERVICE_H
#define RADIO_SELECT_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    eRadioProtocolIcomCiv = 1,
    eRadioProtocolYaesuCat = 2
} RadioProtocol_t;

/* How to bind one radio: the model's driver, with the setup's choices. */
typedef struct
{
    uint16_t usModel;
    const char * pcName;
    RadioProtocol_t eProtocol;
    bool xPairedPorts;     /* two single-port bridges told apart by the serial string's last letter (A control, B second) */
    uint32_t ulBaud;
    uint8_t ucStopBits;    /* 1 or 2 */
    uint8_t ucCivAddress;  /* CI-V only */
    bool xUseTuner;
    uint8_t ucAudioPath;   /* radio_select::audio_* */
} RadioBindPlan_t;

/* A setup has been handed over: binding may start. */
bool xRadioSelectReady( void );

/* True once for each setup handed over since the last call: rebind. */
bool xRadioSelectTakeChange( void );

/* The plan for a serial device with this USB identity under the setup in
 * force, or false when the setup does not accept it. */
bool xRadioSelectPlan( uint16_t usVID,
                       uint16_t usPID,
                       RadioBindPlan_t * pxPlan );

/* What radio_link.c did. */
void vRadioSelectBound( const RadioBindPlan_t * pxPlan,
                        uint16_t usVID,
                        uint16_t usPID,
                        uint8_t ucPort );
void vRadioSelectWaiting( const char * pcReason );
void vRadioSelectRefused( uint16_t usModel,
                          uint16_t usVID,
                          uint16_t usPID,
                          const char * pcReason );

/* The service attaches the selector (before the scheduler starts). */
void vRadioSelectAttach( void );

#ifdef __cplusplus
}
#endif

#endif /* RADIO_SELECT_SERVICE_H */
