# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later AND MIT
# Portions Copyright (C) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors.
# The local demo MIT notice is retained in third_party/notices/A7-demo-MIT.txt.

# GDB memory map for stage 2 (ca7_core0_ddr, running from DDR): the SYSRAM
# map (a7_memory_map.gdb, which explains why GDB must be given one) plus the
# DDR.  Use it only once stage 1 has brought the DDR up: an access to the DDR
# before then can lock up the bus.
#   source board/stm32mp157d-dk1/debug/a7_memory_map_ddr.gdb

source board/stm32mp157d-dk1/debug/a7_memory_map.gdb

# DDR3L, 512 MB (cached in stage 2).
mem 0xC0000000 0xE0000000 rw
