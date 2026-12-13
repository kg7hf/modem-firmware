# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Two-stage SD card writer (sdcard_writer_ddr), armed: ERASES the card's
# partition table and writes the GPT with fsbl1, fsbl2 (stage 1) and ssbl
# (stage 2), then reads everything back.
# ulWriterArm is in .data: "load" sets it to 0, Reset_Handler leaves it, so
# it has to be set here, between load and run.
# Stage 1 (ca7_fsbl) must be running and waiting, with the DDR up.  Run from
# the project folder, with OpenOCD up.
source board/stm32mp157d-dk1/debug/a7_memory_map_ddr.gdb
file build/dk1-debug/sdcard_writer_ddr.elf
target extended-remote :3333
monitor a7_prepare_load
load
compare-sections
set var ulWriterArm = 0x57524954
print/x ulWriterArm
monitor resume 0xc0000040
# Close the probe cleanly (killing OpenOCD has left the ST-LINK wedged).
monitor shutdown
