/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The M4's image, carried in the M7's flash image for m4_start.c to copy:
 * its TCM part and its OCRAM part (cm4_itcm.bin, cm4_ocram.bin, made from
 * cm4.elf by platform.cmake; the build puts them on the assembler's
 * include path).
 */

    .section .rodata.m4_image, "a"

    .balign 4
    .global m4_itcm_image
    .global m4_itcm_image_end
m4_itcm_image:
    .incbin "cm4_itcm.bin"
m4_itcm_image_end:

    .balign 4
    .global m4_ocram_image
    .global m4_ocram_image_end
m4_ocram_image:
    .incbin "cm4_ocram.bin"
m4_ocram_image_end:
