/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later AND MIT
 * Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
 * The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.
 */

/*
 * STM32MP157 Cortex-A7 firmware, derived from the FreeRTOS
 * CORTEX_A7_STM32MP157_DK_GCC community demo (MIT).
 */

/*
 * Reset entry, exception vectors and C runtime start-up for the Cortex-A7.
 *
 * The image is entered either by a debugger (gdb "load" sets the PC to
 * Reset_Handler) or by the boot ROM.  In both cases the core is in the secure
 * world.  Whatever ran before may have left the MMU and caches on, so they are
 * cleaned and turned off here, and turned back on by SystemInit() with the
 * firmware's own translation table.
 */

    .syntax unified
    .arm

    .equ    MODE_FIQ,   0x11
    .equ    MODE_IRQ,   0x12
    .equ    MODE_SVC,   0x13
    .equ    MODE_ABT,   0x17
    .equ    MODE_UND,   0x1B
    .equ    MODE_SYS,   0x1F

    .equ    SCTLR_M,    ( 1 << 0 )  /* MMU enable. */
    .equ    SCTLR_C,    ( 1 << 2 )  /* Data and unified cache enable. */
    .equ    SCTLR_Z,    ( 1 << 11 ) /* Branch prediction enable. */
    .equ    SCTLR_I,    ( 1 << 12 ) /* Instruction cache enable. */
    .equ    SCTLR_V,    ( 1 << 13 ) /* High vectors. */

    .extern FreeRTOS_SWI_Handler
    .extern FreeRTOS_IRQ_Handler
    .extern SystemInit
    .extern vBoardFaultHandler
    .extern main

/*-----------------------------------------------------------*/

    .section .vectors, "ax"
    .align  5
    .global _vector_table
_vector_table:
    LDR     PC, prvResetAddr
    LDR     PC, prvUndefAddr
    LDR     PC, prvSVCAddr
    LDR     PC, prvPrefetchAbortAddr
    LDR     PC, prvDataAbortAddr
    NOP                                 /* Reserved. */
    LDR     PC, prvIRQAddr
    LDR     PC, prvFIQAddr

prvResetAddr:           .word   Reset_Handler
prvUndefAddr:           .word   Undefined_Handler
prvSVCAddr:             .word   FreeRTOS_SWI_Handler
prvPrefetchAbortAddr:   .word   Prefetch_Abort_Handler
prvDataAbortAddr:       .word   Data_Abort_Handler
                        .word   0
prvIRQAddr:             .word   FreeRTOS_IRQ_Handler
prvFIQAddr:             .word   FIQ_Handler

/*-----------------------------------------------------------*/

    .section .text.Reset_Handler, "ax"
    .global Reset_Handler
    .type   Reset_Handler, %function
Reset_Handler:
    CPSID   if

    /* Only core 0 runs this image.  Any other core waits forever. */
    MRC     p15, 0, r0, c0, c0, 5       /* MPIDR. */
    ANDS    r0, r0, #0xFF
    BNE     prvSecondaryCorePark

    CPS     #MODE_SVC

    /* Discard (invalidate, do NOT clean) everything in the data caches, then
     * turn the MMU, caches and branch predictor off.
     *
     * Nothing cached is worth keeping here.  After the boot ROM the caches
     * are off.  After a debugger load, the image was written straight to
     * memory with the MMU off, and every cached line, in L1 or in the 256 KB
     * L2, belongs to the PREVIOUS program.  Cleaning would write that
     * program's dirty lines back over the freshly loaded image.  That was
     * the intermittent "load did not take" problem: compare-sections (which
     * reads memory) matched, yet the old program's code ran.  An earlier
     * stage that left the caches on with data the new image needs would
     * call for a clean, but no boot path of ours does that. */
    BL      vCacheInvalidateAll

    MRC     p15, 0, r0, c1, c0, 0       /* SCTLR. */
    BIC     r0, r0, #( SCTLR_M | SCTLR_C )
    BIC     r0, r0, #( SCTLR_Z | SCTLR_I | SCTLR_V )
    MCR     p15, 0, r0, c1, c0, 0
    ISB

    MOV     r0, #0
    MCR     p15, 0, r0, c7, c5, 0       /* ICIALLU: invalidate I-cache. */
    MCR     p15, 0, r0, c7, c5, 6       /* BPIALL: invalidate branch predictor. */
    MCR     p15, 0, r0, c8, c7, 0       /* TLBIALL: invalidate TLBs. */
    DSB
    ISB

    /* Point the exception vectors at this image. */
    LDR     r0, =_vector_table
    MCR     p15, 0, r0, c12, c0, 0      /* VBAR. */
    ISB

    /* A stack for every exception mode.  SVC is used by main() before the
     * scheduler starts, and by the FreeRTOS IRQ handler afterwards. */
    CPS     #MODE_FIQ
    LDR     sp, =__fiq_stack_top
    CPS     #MODE_IRQ
    LDR     sp, =__irq_stack_top
    CPS     #MODE_ABT
    LDR     sp, =__abt_stack_top
    CPS     #MODE_UND
    LDR     sp, =__und_stack_top
    CPS     #MODE_SYS
    LDR     sp, =__sys_stack_top
    CPS     #MODE_SVC
    LDR     sp, =__svc_stack_top

    /* Enable VFP and NEON before any C code runs, as the compiler is free to
     * use them.  CPACR: full access to cp10 and cp11.  FPEXC.EN = 1. */
    MRC     p15, 0, r0, c1, c0, 2
    ORR     r0, r0, #( 0xF << 20 )
    MCR     p15, 0, r0, c1, c0, 2
    ISB
    MOV     r0, #0x40000000
    VMSR    fpexc, r0

    /* Zero .bss.  The image is loaded straight into RAM, so .data is already
     * in place and needs no copy. */
    LDR     r0, =__bss_start__
    LDR     r1, =__bss_end__
    MOV     r2, #0
1:
    CMP     r0, r1
    STRLO   r2, [r0], #4
    BLO     1b

    /* MMU, caches, and the rest of the early CPU set-up. */
    BL      SystemInit

    /* Static constructors (C++ or __attribute__((constructor))). */
    LDR     r4, =__init_array_start
    LDR     r5, =__init_array_end
2:
    CMP     r4, r5
    BHS     3f
    LDR     r0, [r4], #4
    BLX     r0
    B       2b
3:
    BL      main

    /* main() should never return. */
4:
    WFI
    B       4b

prvSecondaryCorePark:
    WFE
    B       prvSecondaryCorePark

    .ltorg

/*-----------------------------------------------------------*/

/*
 * Clean and invalidate all data and unified caches to the point of coherency,
 * by set/way.  This is the standard ARMv7-A sequence (see the ARM
 * Architecture Reference Manual, ARMv7-A and ARMv7-R edition).  It is called
 * from C, so it saves the callee-saved registers it uses (r4-r11) on the
 * stack; without that, the caller's frame pointer came back as garbage.
 */
    .section .text.vCacheCleanInvalidateAll, "ax"
    .global vCacheCleanInvalidateAll
    .type   vCacheCleanInvalidateAll, %function
vCacheCleanInvalidateAll:
    PUSH    {r4-r11}
    DMB
    MRC     p15, 1, r0, c0, c0, 1       /* CLIDR. */
    ANDS    r3, r0, #0x07000000         /* Level of coherency. */
    MOV     r3, r3, LSR #23             /* r3 = LoC * 2. */
    BEQ     5f
    MOV     r10, #0                     /* r10 = level * 2. */
1:
    ADD     r2, r10, r10, LSR #1        /* r2 = level * 3. */
    MOV     r1, r0, LSR r2
    AND     r1, r1, #7                  /* Cache type at this level. */
    CMP     r1, #2
    BLT     4f                          /* No data cache at this level. */
    MCR     p15, 2, r10, c0, c0, 0      /* CSSELR: select the level. */
    ISB
    MRC     p15, 1, r1, c0, c0, 0       /* CCSIDR. */
    AND     r2, r1, #7
    ADD     r2, r2, #4                  /* log2( line length in bytes ). */
    LDR     r4, =0x3FF
    ANDS    r4, r4, r1, LSR #3          /* Maximum way number. */
    CLZ     r5, r4                      /* Bit position of the way field. */
    LDR     r7, =0x7FFF
    ANDS    r7, r7, r1, LSR #13         /* Maximum set number. */
2:
    MOV     r9, r4
3:
    ORR     r11, r10, r9, LSL r5
    ORR     r11, r11, r7, LSL r2
    MCR     p15, 0, r11, c7, c14, 2     /* DCCISW: clean and invalidate by set/way. */
    SUBS    r9, r9, #1
    BGE     3b
    SUBS    r7, r7, #1
    BGE     2b
4:
    ADD     r10, r10, #2
    CMP     r3, r10
    BGT     1b
5:
    MOV     r10, #0
    MCR     p15, 2, r10, c0, c0, 0      /* CSSELR back to level 1. */
    DSB
    ISB
    POP     {r4-r11}
    BX      lr

    .ltorg

/*
 * Invalidate (discard, without writing back) all data and unified caches to
 * the point of coherency, by set/way.  Same walk as vCacheCleanInvalidateAll
 * with DCISW in place of DCCISW.  Used on reset; see Reset_Handler.
 */
    .section .text.vCacheInvalidateAll, "ax"
    .global vCacheInvalidateAll
    .type   vCacheInvalidateAll, %function
vCacheInvalidateAll:
    DMB
    MRC     p15, 1, r0, c0, c0, 1       /* CLIDR. */
    ANDS    r3, r0, #0x07000000         /* Level of coherency. */
    MOV     r3, r3, LSR #23             /* r3 = LoC * 2. */
    BEQ     5f
    MOV     r10, #0                     /* r10 = level * 2. */
1:
    ADD     r2, r10, r10, LSR #1        /* r2 = level * 3. */
    MOV     r1, r0, LSR r2
    AND     r1, r1, #7                  /* Cache type at this level. */
    CMP     r1, #2
    BLT     4f                          /* No data cache at this level. */
    MCR     p15, 2, r10, c0, c0, 0      /* CSSELR: select the level. */
    ISB
    MRC     p15, 1, r1, c0, c0, 0       /* CCSIDR. */
    AND     r2, r1, #7
    ADD     r2, r2, #4                  /* log2( line length in bytes ). */
    LDR     r4, =0x3FF
    ANDS    r4, r4, r1, LSR #3          /* Maximum way number. */
    CLZ     r5, r4                      /* Bit position of the way field. */
    LDR     r7, =0x7FFF
    ANDS    r7, r7, r1, LSR #13         /* Maximum set number. */
2:
    MOV     r9, r4
3:
    ORR     r11, r10, r9, LSL r5
    ORR     r11, r11, r7, LSL r2
    MCR     p15, 0, r11, c7, c6, 2      /* DCISW: invalidate by set/way. */
    SUBS    r9, r9, #1
    BGE     3b
    SUBS    r7, r7, #1
    BGE     2b
4:
    ADD     r10, r10, #2
    CMP     r3, r10
    BGT     1b
5:
    MOV     r10, #0
    MCR     p15, 2, r10, c0, c0, 0      /* CSSELR back to level 1. */
    DSB
    ISB
    BX      lr

    .ltorg

/*-----------------------------------------------------------*/

/*
 * Fault vectors.  Each one reports the fault on the console and stops.  The
 * fault type goes in r0, the exception return address in r1 and the saved
 * CPSR in r2.
 */
    .section .text.FaultHandlers, "ax"

    .global Undefined_Handler
    .type   Undefined_Handler, %function
Undefined_Handler:
    MOV     r0, #0
    B       prvFaultCommon

    .global Prefetch_Abort_Handler
    .type   Prefetch_Abort_Handler, %function
Prefetch_Abort_Handler:
    MOV     r0, #1
    B       prvFaultCommon

    .global Data_Abort_Handler
    .type   Data_Abort_Handler, %function
Data_Abort_Handler:
    MOV     r0, #2
    B       prvFaultCommon

    .global FIQ_Handler
    .type   FIQ_Handler, %function
FIQ_Handler:
    MOV     r0, #3
    B       prvFaultCommon

prvFaultCommon:
    MOV     r1, lr
    MRS     r2, spsr
    BL      vBoardFaultHandler
6:
    B       6b

    .end
