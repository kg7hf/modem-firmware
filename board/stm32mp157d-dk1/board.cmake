# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Board: STM32MP157D-DK1.
#
# What is particular to this board rather than to the chip: its LED, its
# PMIC (STPMIC1), its DDR3L parameters, its console pins and the debugger
# scripts.  The board picks the platform (chip) it is built on.

set(BOARD_NAME stm32mp157d-dk1)
set(BOARD_PLATFORM stm32mp15)
set(BOARD_DIR "${CMAKE_CURRENT_LIST_DIR}")

# Board code built into every Cortex-A7 image.
set(BOARD_CA7_SOURCES
    "${BOARD_DIR}/src/board.c"
    "${BOARD_DIR}/src/stpmic1.c"
    "${BOARD_DIR}/src/led.c")

# The board's part of the hal (the LED), in the A7 images that run a role.
set(BOARD_CA7_HAL_SOURCES
    "${BOARD_DIR}/src/hal_led.cpp")

set(BOARD_INCLUDE_DIRS "${BOARD_DIR}/include")
