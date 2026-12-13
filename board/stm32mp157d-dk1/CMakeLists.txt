# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The STM32MP157D-DK1's images: which role runs on which core.
#
#   cm4            io (USB, radio, audio) and control (the station's control
#                  plane and the PC link's ALE1 endpoint) on the Cortex-M4;
#                  the A7 copies cm4.bin into RETRAM and cm4_sram2.bin into
#                  MCU SRAM2, and starts it
#   ca7_core0_ddr  modem on A7 core 0: the transmit encoder and the streaming
#                  decoder, which share the core because the station
#                  is simplex (MODEM_TX_RENDER: the transmit storage is 16 MB
#                  of DDR); linked for DDR, cached: stage 2 of the two-stage
#                  boot (boot/stm32mp15), and the image VS Code loads and
#                  debugs (.vscode/launch.json).  Stage 1 has brought the DDR
#                  up and set the clock tree, which it adopts
#                  (boardDDR_IS_INITIALISED).  The encoder and decoder need
#                  the DDR, so there is no SYSRAM build of it.
#
# A7 core 1 (the block decoder) gets its own image, linker script and
# configuration once it is started.  The A7 never runs control.

set(IMAGES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/images")

# The M4 first: the A7 image carries cm4.bin.  io starts first: it provides
# the PC link control uses.
modem_image(cm4
    CORE cm4
    LINKER ${CM4_LINKER_SCRIPT}
    CONFIG ${IMAGES_DIR}/cm4
    ROLES io control
    DEFINITIONS CONTROL_RECEPTIONS=1)

modem_image(ca7_core0_ddr
    CORE ca7
    LINKER ${CA7_DDR_LINKER_SCRIPT}
    CONFIG ${IMAGES_DIR}/ca7_core0
    ROLES modem
    DEFINITIONS boardDDR_IS_INITIALISED MODEM_TX_RENDER=1)
