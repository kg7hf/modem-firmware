/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * A53 probe entry (AArch64, EL3 after reset): mask interrupts, set the
 * stack (MSRAM, below 0x70180000), call a53_main.  Built with the installed
 * clang (boot/am64x/CMakeLists.txt).
 */
    .section .text.entry, "ax"
    .global a53_entry
a53_entry:
    msr daifset, #0xf
    ldr x0, =__a53_stack_top
    mov sp, x0
    bl a53_main
1:  wfe
    b 1b
