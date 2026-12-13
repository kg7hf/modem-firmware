/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The probe images the R5F self-test carries and starts (cores.cpp): the
 * build's binaries of m4f_probe and a53_probe (boot/am64x/CMakeLists.txt).
 */
    .section .rodata.probe_images, "a"
    .balign 8
    .global m4f_probe_image, m4f_probe_image_end
m4f_probe_image:
    .incbin "m4f_probe.bin"
m4f_probe_image_end:

    .balign 8
    .global a53_probe_image, a53_probe_image_end
a53_probe_image:
    .incbin "a53_probe.bin"
a53_probe_image_end:
