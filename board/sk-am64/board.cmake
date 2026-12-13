# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Board: TI SK-AM64 starter kit (PCB PROC100E3), AM6442 GP, SR1.0, S speed
# grade (A53 1 GHz, R5F 800 MHz, M4F 400 MHz).
#
# What is particular to this board rather than to the chip: 2 GiB LPDDR4
# (brought up by TI's UART bootloader), a 64 MiB OSPI NOR flash
# (S28HS512T on OSPI0), the 64 KiB board-ID EEPROM (I2C0, 0x51), the
# console and PC link on J11 (a CP2105: MAIN_UART0 and MCU_UART0), and the
# USB0 Type-A host port for the radio.  The board picks the platform (chip)
# it is built on.

set(BOARD_NAME sk-am64)
set(BOARD_PLATFORM am64x)
set(BOARD_DIR "${CMAKE_CURRENT_LIST_DIR}")

set(BOARD_SOURCES "")
set(BOARD_INCLUDE_DIRS "")
