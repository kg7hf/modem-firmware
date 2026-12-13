/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Stage 1's update mode: a new stage 2 or M4 image over the console UART
 * (the ST-LINK virtual COM port), written to the card's ssbl or m4
 * partition.  The PC side is boot/stm32mp15/tools/fsbl_update.py; the
 * protocol is described in fsbl_update.c.
 */

#ifndef FSBL_UPDATE_H
#define FSBL_UPDATE_H

#include <stdint.h>

#include "stage2_image.h"
#include "m4_image.h"

/* 1 once fsbl_update.py's call has been heard on the console (it sends the
 * call continuously), else 0.  Reads whatever is waiting; does not block. */
int32_t lFsblUpdatePoll( void );

/* Receive a stage 2 or M4 image, check it, write it to its partition (the
 * header's magic says which) and read it back.  0 when the card holds the
 * new image; -1 (with the reason printed) when not.  The card is written
 * only once the whole image has arrived and its CRC matches. */
int32_t lFsblUpdate( void );

/* From fsbl_main.c.  Each parses and checks a header (stage2_image.h,
 * m4_image.h): 0, or -1 with the reason printed. */
uint32_t ulFsblCRC32( uint32_t ulCRC,
                      const volatile uint8_t * pucData,
                      uint32_t ulLength );
int32_t lFsblParseHeader( const volatile uint8_t * pucBlock,
                          Stage2Header_t * pxHeader );
int32_t lFsblParseM4Header( const volatile uint8_t * pucBlock,
                            M4ImageHeader_t * pxHeader );

#endif /* FSBL_UPDATE_H */
