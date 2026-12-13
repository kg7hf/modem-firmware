# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Board: NXP MIMXRT1170-EVK (the original EVK, not the EVKB).
#
# What is particular to this board rather than to the chip: its flash (an
# ISSI IS25WP128, 16 MB, which the boot header in the platform is set up
# for), the console pins (LPUART1 to the debug probe's serial port) and the
# user LED.  The board picks the platform (chip) it is built on.

set(BOARD_NAME mimxrt1170-evk)
set(BOARD_PLATFORM imxrt1170)
set(BOARD_DIR "${CMAKE_CURRENT_LIST_DIR}")

# Board code in every image (both cores use the LED; the M7 the console pins).
set(BOARD_SOURCES
    "${BOARD_DIR}/src/board.cpp")

set(BOARD_INCLUDE_DIRS "${BOARD_DIR}/include")
