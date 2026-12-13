# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Role "io": USB device (to the PC) and host (to the radio), the radio, and
# (later) the codec.  TinyUSB carries both stacks.
#
# role_io_attach(image) adds the role to an image (cmake/image.cmake).  The
# role is compiled inside each image that holds it, with that image's FreeRTOS
# configuration and CPU flags.  The image's platform supplies, for the image's
# core:
#   PLATFORM_<CORE>_TINYUSB_SOURCES       TinyUSB's controller drivers and chip ports
#   PLATFORM_<CORE>_TINYUSB_INCLUDE_DIRS  tusb_platform_config.h and port headers
#   PLATFORM_<CORE>_INCLUDE_DIRS          the platform headers those ports use

set(ROLE_IO_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(TINYUSB_DIR "${PROJECT_SOURCE_DIR}/third_party/tinyusb")

# The radio and USB-host service (portable: no chip headers).
include(${PROJECT_SOURCE_DIR}/services/radio_host/sources.cmake)

function(role_io_attach image)
    get_target_property(core ${image} IMAGE_CORE)
    get_target_property(kernel ${image} IMAGE_KERNEL)
    string(TOUPPER "${core}" core_upper)
    set(tinyusb ${image}_tinyusb)

    # TinyUSB: the role's classes and the platform's controller ports, built
    # for size in every configuration (on the STM32MP157's M4 the stacks do
    # not fit the 64 KB RETRAM at -O0).
    add_library(${tinyusb} STATIC
        ${TINYUSB_DIR}/src/tusb.c
        ${TINYUSB_DIR}/src/common/tusb_fifo.c
        ${TINYUSB_DIR}/src/device/usbd.c
        ${TINYUSB_DIR}/src/class/cdc/cdc_device.c
        ${TINYUSB_DIR}/src/host/usbh.c
        ${TINYUSB_DIR}/src/host/hub.c
        ${TINYUSB_DIR}/src/class/cdc/cdc_host.c
        ${RADIO_HOST_EHCI_SOURCE}       # fixed copy of TinyUSB's ehci.c, see its header
        ${PLATFORM_${core_upper}_TINYUSB_SOURCES})
    target_include_directories(${tinyusb} SYSTEM PUBLIC
        ${TINYUSB_DIR}/src
        ${ROLE_IO_DIR}/usb               # tusb_config.h (role half)
        ${PLATFORM_${core_upper}_TINYUSB_INCLUDE_DIRS})
    target_include_directories(${tinyusb} PUBLIC ${RADIO_HOST_INCLUDE_DIRS})
    target_include_directories(${tinyusb} PRIVATE ${PLATFORM_${core_upper}_INCLUDE_DIRS})
    target_link_libraries(${tinyusb} PUBLIC ${kernel})
    platform_library_settings(${tinyusb} ${core})
    target_compile_options(${tinyusb} PRIVATE -Os)

    target_sources(${image} PRIVATE
        ${ROLE_IO_DIR}/io.cpp
        ${ROLE_IO_DIR}/usb/usb_device.cpp
        ${ROLE_IO_DIR}/usb/usb_descriptors.cpp
        ${ROLE_IO_DIR}/usb/usb_host.cpp
        ${RADIO_HOST_SOURCES})
    target_include_directories(${image} PRIVATE ${ROLE_IO_DIR})
    target_link_libraries(${image} PRIVATE ${tinyusb})
endfunction()
