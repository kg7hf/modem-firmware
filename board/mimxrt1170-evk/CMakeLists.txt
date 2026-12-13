# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The MIMXRT1170-EVK's images: which role runs on which core.
#
#   cm4   io (USB: the PC on OTG1, the radio on OTG2) and control on the
#         Cortex-M4, from its TCM and OCRAM; the M7 carries it, copies it
#         there and starts it
#   cm7   modem on the Cortex-M7, the boot core, executing in place from
#         the board's flash (cm7.bin is the flash contents from 0x30000000);
#         the transmit storage in the board's SDRAM (MODEM_TX_RENDER), not
#         yet tested on hardware

set(IMAGES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/images")

modem_image(cm4
    CORE cm4
    LINKER ${CM4_TCM_LINKER_SCRIPT}
    CONFIG ${IMAGES_DIR}/cm4
    ROLES io control
    DEFINITIONS CONTROL_RECEPTIONS=1)

modem_image(cm7
    CORE cm7
    LINKER ${CM7_FLASH_LINKER_SCRIPT}
    CONFIG ${IMAGES_DIR}/cm7
    ROLES modem
    DEFINITIONS MODEM_TX_RENDER=1)   # MODEM_RX_BENCH=1: time the decoder at start (no M4 receive then)

platform_carry_m4_image(cm7 cm4)
