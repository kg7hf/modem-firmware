# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Two-stage SD card writer (sdcard_writer_ddr), dry run: load it into DDR
# and run it unarmed.  It initialises the card and prints its identity and
# partition table; it writes nothing.
# Stage 1 (ca7_fsbl) must be running and waiting, with the DDR up.  Run from
# the project folder, with OpenOCD up.
source board/stm32mp157d-dk1/debug/a7_memory_map_ddr.gdb
file build/dk1-debug/sdcard_writer_ddr.elf
target extended-remote :3333
monitor a7_prepare_load
load
compare-sections
print/x ulWriterArm
monitor resume 0xc0000040
# Close the probe cleanly (killing OpenOCD has left the ST-LINK wedged).
monitor shutdown
