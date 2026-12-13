/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The stage-2 image on the SD card, as stage 1 reads it.
 *
 * It sits at the start of the card's "ssbl" partition (LBA ssblFIRST_LBA,
 * boot/stm32mp15/tools/make_sdcard.py): a 32-byte header, then the image (the stage-2 ELF's
 * load image, objcopy -O binary), padded to whole 512-byte blocks.
 * boot/stm32mp15/tools/make_stage2.py writes it; keep the two in step.
 *
 * All fields little-endian.  Both CRCs are the standard CRC-32 (reflected,
 * polynomial 0xEDB88320, initial and final XOR 0xFFFFFFFF: zlib's crc32).
 */

#ifndef STAGE2_IMAGE_H
#define STAGE2_IMAGE_H

#include <stdint.h>

#define ssblMAGIC            0x3253464DUL   /* "MFS2": modem firmware, stage 2 */
#define ssblVERSION          1UL
#define ssblFIRST_LBA        1058UL         /* right after fsbl2 (LBA 546-1057) */
#define ssblPARTITION_LBAS   16384UL        /* 8 MiB */

/* The partition after ssbl, "config": the M4's saved station settings
 * (services/ale_station/settings_store.hpp).  Card rewrites keep what is in
 * it, so the settings survive a firmware update. */
#define settingsFIRST_LBA       ( ssblFIRST_LBA + ssblPARTITION_LBAS )   /* 17442 */
#define settingsPARTITION_LBAS  2048UL                                   /* 1 MiB */

/* The partition after config, "m4", holds the M4 image
 * (platform/stm32mp15/include/m4_image.h, m4imgFIRST_LBA). */

typedef struct
{
    uint32_t ulMagic;        /* ssblMAGIC */
    uint32_t ulVersion;      /* ssblVERSION */
    uint32_t ulLoadAddress;  /* where the image's first byte goes (in DDR) */
    uint32_t ulEntry;        /* where stage 1 jumps (Reset_Handler) */
    uint32_t ulImageBytes;   /* image length, not counting the header */
    uint32_t ulImageCRC;     /* CRC-32 of the image */
    uint32_t ulReserved;     /* 0 */
    uint32_t ulHeaderCRC;    /* CRC-32 of the 28 bytes above */
} Stage2Header_t;

#endif /* STAGE2_IMAGE_H */
