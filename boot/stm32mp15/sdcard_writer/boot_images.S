/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The two-stage boot images the DDR build of the SD card writer
 * (sdcard_writer_ddr) puts on the card, built in at link time: stage 1
 * (ca7_fsbl.stm32, for fsbl1 and fsbl2), stage 2 (ca7_core0_ddr.stage2, for
 * ssbl) and the M4 image (cm4.m4img, for m4).  The build passes the folder
 * holding them to the assembler with -I.
 */

    .section .rodata.fsbl_image, "a"
    .balign 4
    .global ucFsblImage
    .global ucFsblImageEnd

ucFsblImage:
    .incbin "ca7_fsbl.stm32"
ucFsblImageEnd:
    .balign 4

    .section .rodata.ssbl_image, "a"
    .balign 4
    .global ucSsblImage
    .global ucSsblImageEnd

ucSsblImage:
    .incbin "ca7_core0_ddr.stage2"
ucSsblImageEnd:
    .balign 4

    .section .rodata.m4_image, "a"
    .balign 4
    .global ucM4Image
    .global ucM4ImageEnd

ucM4Image:
    .incbin "cm4.m4img"
ucM4ImageEnd:
    .balign 4
