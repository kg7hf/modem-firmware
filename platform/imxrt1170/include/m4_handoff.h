/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Boot hand-off block between the M7 (which starts the M4) and the M4, at
 * the start of the shared OCRAM (memory_map.h, mmSHARED_*). As on the DK1
 * (platform/stm32mp15/include/m4_handoff.h); the M7 clears and fills it
 * before releasing the M4. Afterwards:
 *
 *   field             written by   read by
 *   magic..chip_uid   M7           M4        (set once before the M4 starts)
 *   m4_state          M4           M7
 *   m4_heartbeat      M4           M7
 *   m4_fault_*        M4           M7
 *   log_head          M4           M7        (bytes ever written)
 *   log_tail          M7           M4        (bytes ever consumed)
 *   log_dropped       M4           M7
 *
 * The log is a single-producer (M4), single-consumer (M7) byte ring.
 */

#ifndef M4_HANDOFF_H
#define M4_HANDOFF_H

#include <stdint.h>

#define m4hoMAGIC              0x4F48344DUL   /* "M4HO" */
#define m4hoVERSION            1UL
#define m4hoLOG_SIZE           16384UL        /* power of two */

#define m4hoSTATE_RESET        0UL
#define m4hoSTATE_STARTED      1UL            /* M4 reached main() */
#define m4hoSTATE_SCHEDULER    2UL            /* M4 FreeRTOS scheduler running */
#define m4hoSTATE_FAULT        0xDEADUL       /* M4 took a fault (see m4_fault_*) */

typedef struct
{
    uint32_t magic;
    uint32_t version;
    uint32_t mcu_hz;              /* the M4's core clock, as the M7 set it */
    volatile uint32_t m4_state;
    volatile uint32_t m4_heartbeat;
    volatile uint32_t m4_fault_pc;
    volatile uint32_t m4_fault_cfsr;
    volatile uint32_t log_head;
    volatile uint32_t log_tail;
    volatile uint32_t log_dropped;
    uint32_t chip_uid[ 3 ];       /* the chip's unique ID (OCOTP), read by the M7 */
    uint32_t boot_id[ 2 ];        /* a value new at each start, from the M7 */
    char log[ m4hoLOG_SIZE ];
} M4Handoff_t;

#endif /* M4_HANDOFF_H */
