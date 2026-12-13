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
# and, optionally:
#   PLATFORM_<CORE>_USB_DEVICE OFF        no USB device on this core: the role
#                                         runs the host stack only, and the PC
#                                         link comes from the platform (the
#                                         SK-AM64's UART); IO_USB_DEVICE=0
#   PLATFORM_<CORE>_TINYUSB_HCD           the platform's own host controller
#                                         driver (hcd_* and the radio host's
#                                         isochronous API), in place of the
#                                         fixed EHCI driver

set(ROLE_IO_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(TINYUSB_DIR "${PROJECT_SOURCE_DIR}/third_party/tinyusb")

# The radio and USB-host service (portable: no chip headers).
include(${PROJECT_SOURCE_DIR}/services/radio_host/sources.cmake)

function(role_io_attach image)
    get_target_property(core ${image} IMAGE_CORE)
    get_target_property(kernel ${image} IMAGE_KERNEL)
    string(TOUPPER "${core}" core_upper)
    set(tinyusb ${image}_tinyusb)

    if(DEFINED PLATFORM_${core_upper}_USB_DEVICE AND NOT PLATFORM_${core_upper}_USB_DEVICE)
        set(usb_device OFF)
        set(device_stack "")
        set(device_role "")
    else()
        set(usb_device ON)
        set(device_stack ${TINYUSB_DIR}/src/device/usbd.c ${TINYUSB_DIR}/src/class/cdc/cdc_device.c)
        set(device_role ${ROLE_IO_DIR}/usb/usb_device.cpp ${ROLE_IO_DIR}/usb/usb_descriptors.cpp)
    endif()

    if(DEFINED PLATFORM_${core_upper}_TINYUSB_HCD)
        set(host_driver ${PLATFORM_${core_upper}_TINYUSB_HCD})
    else()
        set(host_driver ${RADIO_HOST_EHCI_SOURCE}) # fixed copy of TinyUSB's ehci.c, see its header
    endif()

    # TinyUSB: the role's classes and the platform's controller ports, built
    # for size in every configuration (on the STM32MP157's M4 the stacks do
    # not fit the 64 KB RETRAM at -O0).
    add_library(${tinyusb} STATIC
        ${TINYUSB_DIR}/src/tusb.c
        ${TINYUSB_DIR}/src/common/tusb_fifo.c
        ${device_stack}
        ${TINYUSB_DIR}/src/host/usbh.c
        ${TINYUSB_DIR}/src/host/hub.c
        ${TINYUSB_DIR}/src/class/cdc/cdc_host.c
        ${host_driver}
        ${PLATFORM_${core_upper}_TINYUSB_SOURCES})
    target_include_directories(${tinyusb} SYSTEM PUBLIC
        ${TINYUSB_DIR}/src
        ${ROLE_IO_DIR}/usb               # tusb_config.h (role half)
        ${PLATFORM_${core_upper}_TINYUSB_INCLUDE_DIRS})
    target_include_directories(${tinyusb} PUBLIC ${RADIO_HOST_INCLUDE_DIRS})
    target_include_directories(${tinyusb} PRIVATE ${PLATFORM_${core_upper}_INCLUDE_DIRS})
    target_link_libraries(${tinyusb} PUBLIC ${kernel})
    target_link_libraries(${tinyusb} PRIVATE hal_api) # a platform's own host driver may use the hal
    platform_library_settings(${tinyusb} ${core})
    target_compile_options(${tinyusb} PRIVATE -Os)

    target_sources(${image} PRIVATE
        ${ROLE_IO_DIR}/io.cpp
        ${device_role}
        ${ROLE_IO_DIR}/usb/usb_host.cpp
        ${RADIO_HOST_SOURCES})
    target_include_directories(${image} PRIVATE ${ROLE_IO_DIR})

    if(usb_device)
        target_compile_definitions(${image} PRIVATE IO_USB_DEVICE=1)
    else()
        target_compile_definitions(${image} PRIVATE IO_USB_DEVICE=0)
    endif()
    target_link_libraries(${image} PRIVATE ${tinyusb})
endfunction()
