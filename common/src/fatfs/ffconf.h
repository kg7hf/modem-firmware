/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * FatFs configuration (third_party/fatfs, R0.15) for the firmware: one
 * volume, the SD card (fatfs_disk.c); read-write; long file names; no
 * real-time clock. What the settings store uses (common/src/storage_sd.cpp):
 * mount, open, expand (a contiguous file), seek, close.
 *
 * The same configuration on every board: exFAT (cards over 32 GB come
 * exFAT-formatted, as the RT1170 radio simulator's is) and 64-bit LBAs,
 * which is what lets FatFs read a GPT disk (the DK1's card); FatFs needs
 * exFAT for those.
 */

#define FFCONF_DEF         80286    /* Revision ID: matches ff.h */

#define FF_FS_READONLY     0
#define FF_FS_MINIMIZE     0
#define FF_USE_FIND        0
#define FF_USE_MKFS        0
#define FF_USE_FASTSEEK    0
#define FF_USE_EXPAND      1        /* f_expand: the settings file is contiguous */
#define FF_USE_CHMOD       0
#define FF_USE_LABEL       0
#define FF_USE_FORWARD     0
#define FF_USE_STRFUNC     0
#define FF_PRINT_LLI       0
#define FF_PRINT_FLOAT     0
#define FF_STRF_ENCODE     0

#define FF_CODE_PAGE       437
#define FF_USE_LFN         1        /* static working buffer: one user at a time */
#define FF_MAX_LFN         255
#define FF_LFN_UNICODE     0
#define FF_LFN_BUF         255
#define FF_SFN_BUF         12
#define FF_FS_RPATH        0

#define FF_VOLUMES         1
#define FF_STR_VOLUME_ID   0
#define FF_VOLUME_STRS     "SD"
#define FF_MULTI_PARTITION 0
#define FF_MIN_SS          512
#define FF_MAX_SS          512
#define FF_LBA64           1        /* GPT disks (the DK1's card) */
#define FF_MIN_GPT         0x10000000U
#define FF_USE_TRIM        0

#define FF_FS_TINY         1        /* the volume's one sector buffer serves the file too */
#define FF_FS_EXFAT        1
#define FF_FS_NORTC        1
#define FF_NORTC_MON       1
#define FF_NORTC_MDAY      1
#define FF_NORTC_YEAR      2026
#define FF_FS_NOFSINFO     0
#define FF_FS_LOCK         0
#define FF_FS_REENTRANT    0
#define FF_FS_TIMEOUT      1000
