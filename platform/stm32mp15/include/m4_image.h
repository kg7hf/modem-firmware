/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The M4 image: on the SD card's "m4" partition, and where stage 1 leaves it
 * in the DDR for core 0 to start.
 *
 * boot/stm32mp15/tools/make_m4_image.py builds it (build/<preset>/cm4.m4img)
 * from the M4's two load images (platform/stm32mp15/cm4/STM32MP157DXX_CM4.ld):
 * a 32-byte header, the RETRAM part (cm4.bin), then the SRAM2 part
 * (cm4_sram2.bin), padded to whole 512-byte blocks.  Keep the two in step.
 *
 * Stage 1 (boot/stm32mp15/fsbl) copies the partition, header included, to
 * m4imgSTAGING and checks it.  A debug session puts cm4.m4img there with gdb
 * instead (.vscode/launch.json).  Core 0 (hal_ca7.cpp) checks it again,
 * copies the parts into RETRAM and SRAM2, and starts the M4.  So the M4 is
 * updated without touching stage 2, and stage 2 does not carry it.
 *
 * Header fields, all little-endian.  The image length and CRC sit where
 * stage 2's header has them (stage2_image.h), so the UART update takes both
 * kinds.  Both CRCs are zlib's CRC-32.
 *
 * Plain C: included by stage 1, core 0 and the card writer.
 */

#ifndef M4_IMAGE_H
#define M4_IMAGE_H

#include <stdint.h>

#define m4imgMAGIC              0x344D464DUL   /* "MFM4": modem firmware, M4 */
#define m4imgVERSION            1UL
#define m4imgHEADER_BYTES       32UL

/* The partition after "config" (stage2_image.h). */
#define m4imgFIRST_LBA          19490UL
#define m4imgPARTITION_LBAS     2048UL         /* 1 MiB */

/* The top 1 MiB of the DDR, left out of stage 2's link region
 * (platform/stm32mp15/ca7/STM32MP157DXX_CA7_DDR.ld). */
#define m4imgSTAGING            0xDFF00000UL
#define m4imgSTAGING_BYTES      0x00100000UL

/* Upper bounds of the two parts: RETRAM, and MCU SRAM2 (memory_map.h). */
#define m4imgRETRAM_MAX         0x00010000UL
#define m4imgSRAM2_MAX          0x00020000UL

typedef struct
{
    uint32_t ulMagic;        /* m4imgMAGIC */
    uint32_t ulVersion;      /* m4imgVERSION */
    uint32_t ulRetramBytes;  /* the RETRAM part, first */
    uint32_t ulSram2Bytes;   /* the SRAM2 part, right after it */
    uint32_t ulImageBytes;   /* ulRetramBytes + ulSram2Bytes */
    uint32_t ulImageCRC;     /* CRC-32 of both parts */
    uint32_t ulReserved;     /* 0 */
    uint32_t ulHeaderCRC;    /* CRC-32 of the 28 bytes above */
} M4ImageHeader_t;

#endif /* M4_IMAGE_H */
