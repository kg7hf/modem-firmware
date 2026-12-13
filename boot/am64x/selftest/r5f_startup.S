/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Bare-metal start-up for the self-test on R5FSS0-0.
 *
 * TI's bootloader runs on this same core.  It copies each section of the
 * application image to its address (the vectors into ATCM at 0), then has
 * the system firmware reset the core, which starts at the reset vector with
 * the MPU, caches and interrupts off.  So this code:
 *
 *   - sets a stack for each exception mode, then runs in supervisor mode;
 *   - turns the FPU on (the R5F's VFPv3-D16);
 *   - zeroes .bss (the bootloader copies only what the image holds), runs
 *     the C++ constructors, and calls selftest_main().
 *
 * Every other exception reports itself through selftest_fault() and stops.
 */
    .syntax unified
    .arch armv7-r
    .fpu vfpv3-d16
    .arm

    .equ MODE_FIQ, 0x11
    .equ MODE_IRQ, 0x12
    .equ MODE_SVC, 0x13
    .equ MODE_ABT, 0x17
    .equ MODE_UND, 0x1B
    .equ MASK_IF, 0xC0          /* I and F set: interrupts masked */

/* The vector table, in ATCM at 0: each entry loads the PC from the literal
 * 32 bytes ahead, so the handlers may live anywhere (here in MSRAM). */
    .section .vectors, "ax", %progbits
    .global r5f_vectors
r5f_vectors:
    ldr pc, reset_address
    ldr pc, undefined_address
    ldr pc, svc_address
    ldr pc, prefetch_address
    ldr pc, data_address
    b .                         /* reserved */
    ldr pc, irq_address
    ldr pc, fiq_address
reset_address:      .word r5f_reset
undefined_address:  .word r5f_undefined
svc_address:        .word r5f_svc
prefetch_address:   .word r5f_prefetch_abort
data_address:       .word r5f_data_abort
                    .word 0
irq_address:        .word r5f_irq
fiq_address:        .word r5f_fiq

    .section .text.r5f_reset, "ax", %progbits
    .global r5f_reset
    .type r5f_reset, %function
r5f_reset:
    cpsid if

    /* A stack per mode; supervisor mode (the last) runs the program. */
    cps #MODE_FIQ
    ldr sp, =__stack_fiq_top
    cps #MODE_IRQ
    ldr sp, =__stack_irq_top
    cps #MODE_ABT
    ldr sp, =__stack_abt_top
    cps #MODE_UND
    ldr sp, =__stack_und_top
    cps #MODE_SVC
    ldr sp, =__stack_svc_top

    /* FPU: full access to CP10 and CP11, then FPEXC.EN. */
    mrc p15, 0, r0, c1, c0, 2
    orr r0, r0, #(0xF << 20)
    mcr p15, 0, r0, c1, c0, 2
    isb
    mov r0, #0x40000000
    vmsr fpexc, r0

    /* Zero .bss. */
    ldr r0, =__bss_start
    ldr r1, =__bss_end
    mov r2, #0
1:  cmp r0, r1
    strlo r2, [r0], #4
    blo 1b

    /* C++ constructors. */
    ldr r4, =__init_array_start
    ldr r5, =__init_array_end
2:  cmp r4, r5
    bhs 3f
    ldr r0, [r4], #4
    blx r0
    b 2b

3:  bl selftest_main
    b .
    .size r5f_reset, . - r5f_reset

/* Faults: selftest_fault(kind, address of the faulting instruction).  The
 * offsets follow the Arm ARM's return-address rules for each exception. */
    .macro fault name, kind, offset
    .global \name
    .type \name, %function
\name:
    sub r1, lr, #\offset
    mov r0, #\kind
    cps #MODE_SVC
    bl selftest_fault
    b .
    .size \name, . - \name
    .endm

    fault r5f_undefined, 1, 4
    fault r5f_svc, 2, 4
    fault r5f_prefetch_abort, 3, 4
    fault r5f_data_abort, 4, 8
    fault r5f_irq, 5, 4
    fault r5f_fiq, 6, 4
