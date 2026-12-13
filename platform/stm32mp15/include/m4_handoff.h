/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Boot hand-off block between the A7 (which starts the M4) and the M4.
 *
 * Lives at the start of MCU SRAM3 (memory_map.h, mmSHARED_*).  The A7
 * clears and fills it before releasing the M4; afterwards:
 *
 *   field             written by   read by
 *   magic..stgen_hz,  A7           M4        (set once before the M4 starts)
 *   chip_uid, usb_phy_ready
 *   m4_state          M4           A7
 *   m4_heartbeat      M4           A7
 *   log_head          M4           A7        (bytes ever written)
 *   log_tail          A7           M4        (bytes ever consumed)
 *   log_dropped       M4           A7
 *
 * The log is a single-producer (M4), single-consumer (A7) byte ring: the
 * M4 prints into it and the A7 copies it to the console.  The A7 maps this
 * memory uncached and the M4 has no data cache, so the only ordering needed
 * is a memory barrier between writing the data and publishing the index.
 */

#ifndef M4_HANDOFF_H
#define M4_HANDOFF_H

#include <stdint.h>

#define m4hoMAGIC              0x4F48344DUL   /* "M4HO" */
#define m4hoVERSION            1UL
#define m4hoLOG_SIZE           16384UL        /* power of two; SRAM3 is 64 KB */

#define m4hoSTATE_RESET        0UL
#define m4hoSTATE_STARTED      1UL            /* M4 reached main() */
#define m4hoSTATE_SCHEDULER    2UL            /* M4 FreeRTOS scheduler running */
#define m4hoSTATE_FAULT        0xDEADUL       /* M4 took a fault (see m4_fault_*) */

typedef struct
{
    uint32_t magic;
    uint32_t version;
    uint32_t mcu_hz;              /* M4 core clock, as set by the A7 (PLL3 P) */
    uint32_t stgen_hz;            /* system timer (generic timer) rate */

    volatile uint32_t m4_state;
    volatile uint32_t m4_heartbeat;
    volatile uint32_t m4_fault_pc;
    volatile uint32_t m4_fault_cfsr;

    volatile uint32_t log_head;
    volatile uint32_t log_tail;
    volatile uint32_t log_dropped;

    uint32_t chip_uid[ 3 ];       /* 96-bit device unique ID (A7 reads it from BSEC) */
    uint32_t usb_phy_ready;       /* 1: A7 powered and locked the USB PHY for the OTG */

    char log[ m4hoLOG_SIZE ];
} M4Handoff_t;

#endif /* M4_HANDOFF_H */
