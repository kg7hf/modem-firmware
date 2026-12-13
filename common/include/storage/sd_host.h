/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The chip's SD host controller, as the portable SD card driver
 * (common/src/sd_card.c) uses it: the hardware layer under
 * storage/sd_card.h. One implementation per chip:
 *
 *   STM32MP15  SDMMC1  platform/stm32mp15/ca7/src/sd_host_sdmmc.c
 *   i.MX RT1176 uSDHC1 platform/imxrt1170/src/sd_host_usdhc.c
 *
 * Polled, 1-bit bus, 512-byte single blocks moved by the CPU. Each host
 * knows its board's slot (pins, card power). Returns are 0 or an sdERR_
 * value (storage/sd_card.h).
 */

#ifndef SD_HOST_H
#define SD_HOST_H

#include <stdint.h>

typedef enum
{
    sdhostRESPONSE_NONE,   /* CMD0 */
    sdhostRESPONSE_R1,     /* 48 bits, CRC checked */
    sdhostRESPONSE_R1B,    /* 48 bits, CRC checked, the card may then hold D0 busy */
    sdhostRESPONSE_R2,     /* 136 bits (CID, CSD) */
    sdhostRESPONSE_R3      /* 48 bits, no valid CRC (OCR) */
} SDHostResponse_t;

/* Pins, clocks and card power; the controller reset, powered, its clock
 * at identification speed (about 400 kHz) and running, and at least 74
 * clocks sent. */
int32_t lSDHostStart( void );

/* The SD clock at most ulHz; returns the rate set. */
uint32_t ulSDHostSetClock( uint32_t ulHz );

/* Send a command with no data and wait for its response. pulResponse gets
 * the 32-bit card status or OCR in [0], or for R2 the register's bits
 * [127:0], most significant word first (bits [7:0], the CRC, read 0 or
 * the card's value: the driver ignores them). */
int32_t lSDHostCommand( uint32_t ulIndex,
                        uint32_t ulArgument,
                        SDHostResponse_t eResponse,
                        uint32_t pulResponse[ 4 ] );

/* A single-block read (CMD17) or write (CMD24) command with its 512 bytes
 * of data. On an error the host recovers its data path (and stops the
 * transfer on the card) before it returns. A write returns when the data
 * has been sent; the card may still be programming it. */
int32_t lSDHostReadBlock( uint32_t ulIndex,
                          uint32_t ulArgument,
                          void * pvBuffer );
int32_t lSDHostWriteBlock( uint32_t ulIndex,
                           uint32_t ulArgument,
                           const void * pvBuffer );

#endif /* SD_HOST_H */
