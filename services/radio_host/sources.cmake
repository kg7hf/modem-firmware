# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Radio host service: the radio abstraction, the radio's CI-V control, the
# radio service (an os-frameworks task), the UAC host class and the fixed TinyUSB EHCI driver.  The same
# sources build for every platform (radio_host_port.h says what a platform
# provides):
#
#   roles/io/      the io role (on the STM32MP157: the M4)
#
# An image includes this file and adds
#   RADIO_HOST_SOURCES      to the image that runs FreeRTOS and TinyUSB;
#   RADIO_HOST_EHCI_SOURCE  in place of TinyUSB's src/portable/ehci/ehci.c,
#                           next to the chip's EHCI port;
#   RADIO_HOST_INCLUDE_DIRS to the include path of both.
#
# The radio protocols are radio-control-full (externals/radio-control-full),
# shared with modem-terminal.  Like os-frameworks, its sources are compiled
# into the image with the image's CPU flags (its own CMake builds one library
# for one CPU).  Keep RADIO_CONTROL_SOURCES in step with its CMakeLists.txt.

set(RADIO_HOST_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(RADIO_CONTROL_DIR "${PROJECT_SOURCE_DIR}/externals/radio-control-full")

if(NOT EXISTS "${RADIO_CONTROL_DIR}/include/radio_control/radio.hpp")
    message(FATAL_ERROR "externals/radio-control-full is missing: run git submodule update --init")
endif()

set(RADIO_CONTROL_SOURCES
    "${RADIO_CONTROL_DIR}/src/channel_control.cpp"
    "${RADIO_CONTROL_DIR}/src/icom/icom_civ.cpp"
    "${RADIO_CONTROL_DIR}/src/yaesu/yaesu_ft817.cpp")

set(RADIO_HOST_SOURCES
    "${RADIO_HOST_DIR}/radio/radio_civ.cpp"
    "${RADIO_HOST_DIR}/radio/radio_link.c"
    "${RADIO_HOST_DIR}/radio/radio_select_service.cpp"
    "${RADIO_HOST_DIR}/radio/radio_service.cpp"
    "${RADIO_HOST_DIR}/usb/usb_audio_host.c"
    "${RADIO_HOST_DIR}/usb/usb_host_events.c"
    "${RADIO_HOST_DIR}/usb/usb_request.c"
    ${RADIO_CONTROL_SOURCES})

set(RADIO_HOST_EHCI_SOURCE "${RADIO_HOST_DIR}/usb/ehci_fixed.c")

set(RADIO_HOST_INCLUDE_DIRS
    "${RADIO_HOST_DIR}"
    "${RADIO_HOST_DIR}/radio"
    "${RADIO_HOST_DIR}/usb"
    "${RADIO_CONTROL_DIR}/include")
