# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Platform: the TI AM64x (two Cortex-A53, four Cortex-R5F, one Cortex-M4F,
# and the device manager running TI's system firmware).
#
# On this chip TI's system firmware owns clocks, power, firewalls and the
# other cores; software asks it through TI-SCI messages.  Stage 1 is TI's
# UART (later OSPI) bootloader on R5FSS0-0: it loads the system firmware,
# trains the LPDDR4 and loads an application image (boot/am64x).
#
# Cores, as the boot image names them: r5f0_0 (the boot core), r5f0_1,
# r5f1_0, r5f1_1, a53_0, a53_1, m4f.
#
# For images (cmake/image.cmake), the same interface as every platform:
#   platform_image(target core linker_script)
#   platform_freertos_kernel(target core config_dir)
#   platform_library_settings(target core)
# and here platform_carry_m4f_image(boot_target m4f_target): the boot
# image carries the M4F's and starts it (r5f/m4f_start.cpp).
#
# FreeRTOS ports from the shared kernel: ARM_CRx_No_GIC on the R5F (the
# interrupt dispatch and the tick are the platform's: vim.cpp, tick.cpp),
# ARM_CM4F on the M4F (SysTick).  The A53 (ARM_AARCH64_SRE) comes later.

set(PLATFORM_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(PLATFORM_BOOT_CORE r5f0_0)
set(FREERTOS_DIR "${PROJECT_SOURCE_DIR}/third_party/freertos-kernel")

set(R5F0_0_LINKER_SCRIPT "${PLATFORM_DIR}/r5f/am64x_r5f0_0.ld")
set(M4F_LINKER_SCRIPT "${PLATFORM_DIR}/m4f/am64x_m4f.ld")

# R5F images: start-up (vectors, stacks, MPU and caches), TI-SCI, the VIM
# and the tick, the hal, the modem links' placement.
set(PLATFORM_R5F_SOURCES
    ${PLATFORM_DIR}/r5f/startup_r5f.S
    ${PLATFORM_DIR}/r5f/r5f_mpu.cpp
    ${PLATFORM_DIR}/r5f/ti_sci.cpp
    ${PLATFORM_DIR}/r5f/vim.cpp
    ${PLATFORM_DIR}/r5f/tick.cpp
    ${PLATFORM_DIR}/r5f/hal_r5f.cpp
    ${PLATFORM_DIR}/r5f/watchdog_rti.cpp
    ${PLATFORM_DIR}/src/links.cpp
    ${PROJECT_SOURCE_DIR}/common/src/console_format.cpp
    ${BOARD_SOURCES})

set(PLATFORM_R5F0_0_INCLUDE_DIRS
    ${PLATFORM_DIR}/include
    ${PLATFORM_DIR}/r5f
    ${PROJECT_SOURCE_DIR}/common/src
    ${BOARD_INCLUDE_DIRS})

# The M4F image: start-up, the hal (console into the hand-off block's log
# ring), its watchdog (MCU_RTI0), the PC link (MCU_UART0), USB0 (hal::usb
# and the xHCI core), the modem links.
set(PLATFORM_M4F_SOURCES
    ${PLATFORM_DIR}/m4f/startup_m4f.cpp
    ${PLATFORM_DIR}/m4f/hal_m4f.cpp
    ${PLATFORM_DIR}/m4f/watchdog_mcu_rti.cpp
    ${PLATFORM_DIR}/m4f/pc_link_uart.cpp
    ${PLATFORM_DIR}/m4f/storage_eeprom.cpp
    ${PLATFORM_DIR}/m4f/usb0_host.cpp
    ${PLATFORM_DIR}/m4f/xhci.cpp
    ${PLATFORM_DIR}/src/links.cpp
    ${PROJECT_SOURCE_DIR}/common/src/console_format.cpp
    ${BOARD_SOURCES})

# The io role on the M4F (roles/io/role.cmake): host only, with this
# platform's xHCI driver for TinyUSB; the PC link is the UART.
set(PLATFORM_M4F_USB_DEVICE OFF)
set(PLATFORM_M4F_TINYUSB_HCD ${PLATFORM_DIR}/m4f/hcd_xhci.cpp)
set(PLATFORM_M4F_TINYUSB_SOURCES "")
set(PLATFORM_M4F_TINYUSB_INCLUDE_DIRS ${PLATFORM_DIR}/m4f/usb)

set(PLATFORM_M4F_INCLUDE_DIRS
    ${PLATFORM_DIR}/include
    ${PLATFORM_DIR}/m4f
    ${PROJECT_SOURCE_DIR}/common/src
    ${BOARD_INCLUDE_DIRS})

function(platform_library_settings target core)
    if(core MATCHES "^r5f")
        target_cpu_cr5f(${target})
    elseif(core STREQUAL "m4f")
        target_cpu_cm4(${target})
    else()
        message(FATAL_ERROR "am64x: core '${core}' not supported yet (r5f0_0, m4f)")
    endif()
endfunction()

function(platform_freertos_kernel target core config_dir)
    if(core MATCHES "^r5f")
        set(port ${FREERTOS_DIR}/portable/GCC/ARM_CRx_No_GIC)
        set(port_sources ${port}/port.c ${port}/portASM.S)
    elseif(core STREQUAL "m4f")
        set(port ${FREERTOS_DIR}/portable/GCC/ARM_CM4F)
        set(port_sources ${port}/port.c)
    else()
        message(FATAL_ERROR "am64x: no FreeRTOS port for '${core}' yet")
    endif()

    add_library(${target} STATIC
        ${FREERTOS_DIR}/tasks.c
        ${FREERTOS_DIR}/queue.c
        ${FREERTOS_DIR}/list.c
        ${FREERTOS_DIR}/timers.c
        ${FREERTOS_DIR}/event_groups.c
        ${FREERTOS_DIR}/stream_buffer.c
        ${FREERTOS_DIR}/portable/MemMang/heap_4.c
        ${port_sources})
    target_include_directories(${target} SYSTEM PUBLIC ${FREERTOS_DIR}/include ${port} ${config_dir})
    platform_library_settings(${target} ${core})
endfunction()

function(platform_image target core linker_script)
    if(core MATCHES "^r5f")
        add_executable(${target} ${PLATFORM_R5F_SOURCES})
        target_include_directories(${target} PRIVATE ${PLATFORM_R5F0_0_INCLUDE_DIRS})
    elseif(core STREQUAL "m4f")
        add_executable(${target} ${PLATFORM_M4F_SOURCES})
        target_include_directories(${target} PRIVATE ${PLATFORM_M4F_INCLUDE_DIRS})
        # The M4F's code is -Og in Debug (still debuggable), as on the DK1
        # and the EVK: it has to fit the M4F's 192 KiB IRAM.
        target_compile_options(${target} PRIVATE $<$<CONFIG:Debug>:-Og>)
    else()
        message(FATAL_ERROR "am64x: no images for '${core}' yet")
    endif()

    set_target_properties(${target} PROPERTIES SUFFIX ".elf" LINK_DEPENDS "${linker_script}")
    platform_library_settings(${target} ${core})
    target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Wno-unused-parameter>)
    target_link_options(${target} PRIVATE
        -T${linker_script}
        --specs=nosys.specs
        -Wl,-Map=$<TARGET_FILE_DIR:${target}>/${target}.map
        -Wl,--print-memory-usage
        -Wl,--no-warn-rwx-segments)

    if(core STREQUAL PLATFORM_BOOT_CORE)
        set(boot_core ON)
    else()
        set(boot_core OFF)
    endif()

    set_target_properties(${target} PROPERTIES IMAGE_CORE ${core} IMAGE_BOOT_CORE ${boot_core})

    if(core STREQUAL "m4f")
        # The part the boot core copies into the M4F's IRAM: every loaded
        # section (am64x_m4f.ld); .bss and the MSRAM buffers are zeroed.
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${target}>
            COMMAND ${CMAKE_OBJCOPY} -O binary -j .vectors -j .text -j .ARM.exidx -j .init_array -j .data
                $<TARGET_FILE:${target}> ${CMAKE_BINARY_DIR}/${target}_iram.bin
            BYPRODUCTS ${CMAKE_BINARY_DIR}/${target}_iram.bin
            VERBATIM)
    else()
        # The application image TI's bootloaders load (boot/am64x/README.md).
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${target}>
            COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/boot/am64x/tools/make_appimage.py
                $<TARGET_FILE_DIR:${target}>/${target}.appimage $<TARGET_FILE:${target}>@${core}
            VERBATIM)
    endif()
endfunction()

# The boot image carries the M4F's IRAM part and starts it.  Without this
# call a boot image has no hal::cores (m4f_start.cpp).
function(platform_carry_m4f_image boot_target m4f_target)
    set(source ${PLATFORM_DIR}/r5f/m4f_image.S)
    target_sources(${boot_target} PRIVATE ${PLATFORM_DIR}/r5f/m4f_start.cpp ${source})
    set_source_files_properties(${source} TARGET_DIRECTORY ${boot_target} PROPERTIES
        OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/${m4f_target}_iram.bin"
        INCLUDE_DIRECTORIES ${CMAKE_BINARY_DIR})
    add_dependencies(${boot_target} ${m4f_target})
endfunction()
