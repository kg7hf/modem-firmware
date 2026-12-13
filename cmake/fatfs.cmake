# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# FatFs (third_party/fatfs) for the settings store on an SD card's FAT or
# exFAT volume (common/src/storage_sd.cpp with STORAGE_SD_FATFS=1). A
# platform adds FATFS_SOURCES to the images that use it and FATFS_INCLUDE_DIRS
# to their include path. The third-party files build at -Os with their
# warnings off; the glue (common/src/fatfs) builds like the rest.

set(FATFS_SOURCES
    ${PROJECT_SOURCE_DIR}/third_party/fatfs/ff.c
    ${PROJECT_SOURCE_DIR}/third_party/fatfs/ffunicode.c
    ${PROJECT_SOURCE_DIR}/common/src/fatfs/fatfs_disk.c)

set(FATFS_INCLUDE_DIRS
    ${PROJECT_SOURCE_DIR}/third_party/fatfs
    ${PROJECT_SOURCE_DIR}/common/src/fatfs)   # ffconf.h

set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/third_party/fatfs/ff.c
    ${PROJECT_SOURCE_DIR}/third_party/fatfs/ffunicode.c
    DIRECTORY ${PROJECT_SOURCE_DIR}
    PROPERTIES COMPILE_OPTIONS "-Os;-w")
