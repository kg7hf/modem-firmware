# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The SK-AM64's images: which role runs on which core.
#
#   m4f     io and control on the M4F, from its IRAM; R5FSS0-0 carries it,
#           copies it there and starts it (platform_carry_m4f_image).  io is
#           TinyUSB host on USB0 (timer-polled, through the platform's xHCI
#           driver): the DigiRig's audio and the radio's CAT.  control is the
#           station's control plane and the PC link's ALE1 endpoint; the PC
#           link is MCU_UART0 (J11), from the M4F's platform
#   r5f0_0  the boot core, the modem role for now (the 2G ALE transmit
#           render, checked at start-up)
#
# Planned:
#
#   r5f     modem: 2G ALE
#   a53     modem: the MIL-STD-188-110 decoders
#
# boot/am64x also builds the bare-metal self-test.

set(IMAGES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/images")

modem_image(m4f
    CORE m4f
    LINKER ${M4F_LINKER_SCRIPT}
    CONFIG ${IMAGES_DIR}/m4f
    ROLES io control
    DEFINITIONS CONTROL_RECEPTIONS=1)

modem_image(r5f0_0
    CORE r5f0_0
    LINKER ${R5F0_0_LINKER_SCRIPT}
    CONFIG ${IMAGES_DIR}/r5f0_0
    ROLES modem
    DEFINITIONS MODEM_TX_RENDER=1)

platform_carry_m4f_image(r5f0_0 m4f)
