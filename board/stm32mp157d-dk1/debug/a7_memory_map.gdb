# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later AND MIT
# Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
# The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.

# GDB memory map for the Cortex-A7 firmware.  Source it before connecting:
#   source board/stm32mp157d-dk1/debug/a7_memory_map.gdb
#
# GDB reads memory through the A7 itself, so the MMU applies.  A read of an
# address the MMU table leaves unmapped (address 0 is unmapped on purpose, to
# trap NULL pointers) takes a data abort inside the core's debug logic.  On
# this chip that leaves the A7 unable to halt ("timeout waiting for DSCR bit
# change") until the board is power-cycled.  It happens without anyone asking
# for it: the GDB unwinder following a bad frame, a hover over a NULL
# pointer, a watch expression.
#
# So GDB is told which ranges exist, and refuses everything else with
# "Cannot access memory" without touching the target.  Keep this list in
# step with platform/stm32mp15/ca7/src/mmu_stm32mp1xx.c.  Ranges are [lower, upper).

set mem inaccessible-by-default on

# SYSRAM, 256 KB: the image, stacks and heap.
mem 0x2FFC0000 0x30000000 rw
# MCU SRAM1-4, 384 KB (uncached).
mem 0x30000000 0x30060000 rw
# RETRAM, 64 KB (uncached).
mem 0x38000000 0x38010000 rw
# Peripherals.  Reading the registers of a peripheral whose clock is off can
# still stall the bus, so look only at peripherals the firmware has enabled.
mem 0x40000000 0x60000000 rw
# GIC-400: distributor, CPU interface and virtualisation interfaces.
mem 0xA0021000 0xA0028000 rw
# DDR is not mapped in the SYSRAM build.  If the firmware is built with
# BOARD_DDR_INITIALISED, add:
#   mem 0xC0000000 0xE0000000 rw
