/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The M4F's image, carried in R5FSS0-0's for m4f_start.cpp to copy into
 * the M4F's IRAM: m4f_iram.bin, made from m4f.elf by platform.cmake (the
 * build puts it on the assembler's include path).
 */
    .section .rodata.m4f_image, "a"
    .balign 4
    .global m4f_iram_image
    .global m4f_iram_image_end
m4f_iram_image:
    .incbin "m4f_iram.bin"
m4f_iram_image_end:
