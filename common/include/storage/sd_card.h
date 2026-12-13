/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * An SD card (SD 2.0 and later, standard or high capacity), polled: its
 * identification, then 512-byte single-block reads and writes, in
 * default-speed 1-bit mode. Portable (common/src/sd_card.c): the card
 * protocol only, on top of the chip's SD host controller
 * (storage/sd_host.h). Plain C: the DK1's stage 1 and card writer use it
 * as well as the firmware.
 *
 * The host's data path goes through the CPU, so buffers can be anywhere,
 * including cached memory, with no cache maintenance.
 */

#ifndef SD_CARD_H
#define SD_CARD_H

#include <stdint.h>

#define sdBLOCK_SIZE          512UL

#define sdERR_TIMEOUT         ( -1 )   /* No response from the card. */
#define sdERR_CRC             ( -2 )   /* Response or data CRC error. */
#define sdERR_DATA            ( -3 )   /* Data path error or data timeout. */
#define sdERR_UNSUPPORTED     ( -4 )   /* Card type or CSD this driver does not handle. */
#define sdERR_STATE           ( -5 )   /* Card did not reach the expected state. */
#define sdERR_HOST            ( -6 )   /* The host controller did not come up. */

typedef struct
{
    uint32_t ulBlockCount;       /* 512-byte blocks. */
    uint32_t ulOCR;
    uint32_t ulCID[ 4 ];         /* CID[127:0], most significant word first. */
    uint32_t ulCSD[ 4 ];         /* CSD[127:0], most significant word first. */
    uint16_t usRCA;
    uint8_t ucHighCapacity;      /* 1: SDHC/SDXC (block addressing). */
    uint8_t ucVersion2;          /* 1: answered CMD8 (SD 2.0 or later). */
    uint32_t ulClockHz;          /* SD clock after initialisation. */
} SDCardInfo_t;

/* Start the host and initialise the card. Returns 0 or an sdERR_ value;
 * pxInfo is filled in as far as the sequence got. */
int32_t lSDInit( SDCardInfo_t * pxInfo );

/* Read or write one 512-byte block. ulBlock is a block number on every
 * card type. */
int32_t lSDReadBlock( uint32_t ulBlock,
                      void * pvBuffer );
int32_t lSDWriteBlock( uint32_t ulBlock,
                       const void * pvBuffer );

/* Time, provided by the image that links the driver: the boot loaders'
 * clock.c, the firmware's common/src/storage_sd.cpp. vClockDelayUs may
 * sleep for waits of a millisecond or more. */
uint64_t ullClockNowUs( void );
void vClockDelayUs( uint32_t ulMicroseconds );

#endif /* SD_CARD_H */
