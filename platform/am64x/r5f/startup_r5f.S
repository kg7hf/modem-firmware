/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Start-up for a FreeRTOS image on an AM64x Cortex-R5F (the shared kernel's
 * ARM_CRx_No_GIC port).
 *
 * TI's bootloader copies the image's sections into place (the vectors into
 * ATCM at 0) and has the system firmware reset the core, which starts at
 * the reset vector with the MPU, caches and interrupts off.  This code sets
 * a stack for each exception mode, turns the FPU on, the MPU and caches on
 * (r5f_mpu::enable), zeroes .bss, runs the C++ constructors and calls main()
 * in supervisor mode.  The port runs tasks in system mode and handles
 * interrupts on the supervisor stack.
 *
 * IRQ and SVC go to the port (FreeRTOS_IRQ_Handler, FreeRTOS_SVC_Handler);
 * the other exceptions report through r5f_fault() and stop.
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

    .section .vectors, "ax", %progbits
    .global r5f_vectors
r5f_vectors:
    ldr pc, reset_address
    ldr pc, undefined_address
    ldr pc, svc_address
    ldr pc, prefetch_address
    ldr pc, data_address
    b .
    ldr pc, irq_address
    ldr pc, fiq_address
reset_address:      .word r5f_reset
undefined_address:  .word r5f_undefined
svc_address:        .word FreeRTOS_SVC_Handler
prefetch_address:   .word r5f_prefetch_abort
data_address:       .word r5f_data_abort
                    .word 0
irq_address:        .word FreeRTOS_IRQ_Handler
fiq_address:        .word r5f_fiq

    .section .text.r5f_reset, "ax", %progbits
    .global r5f_reset
    .type r5f_reset, %function
r5f_reset:
    cpsid if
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

    /* The MPU and caches (r5f_mpu.cpp), then .bss (in cached DDR). */
    bl r5f_mpu_enable

    ldr r0, =__bss_start
    ldr r1, =__bss_end
    mov r2, #0
1:  cmp r0, r1
    strlo r2, [r0], #4
    blo 1b

    ldr r4, =__init_array_start
    ldr r5, =__init_array_end
2:  cmp r4, r5
    bhs 3f
    ldr r0, [r4], #4
    blx r0
    b 2b

3:  bl main
    b .
    .size r5f_reset, . - r5f_reset

    .macro fault name, kind, offset
    .global \name
    .type \name, %function
\name:
    sub r1, lr, #\offset
    mov r0, #\kind
    cps #MODE_SVC
    bl r5f_fault
    b .
    .size \name, . - \name
    .endm

    fault r5f_undefined, 1, 4
    fault r5f_prefetch_abort, 3, 4
    fault r5f_data_abort, 4, 8
    fault r5f_fiq, 6, 4
