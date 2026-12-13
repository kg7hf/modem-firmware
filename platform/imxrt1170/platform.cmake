# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Platform: the i.MX RT1176 (a Cortex-M7 and a Cortex-M4).
#
# Chip support only: start-up code, the boot header (M7, execute in place
# from FlexSPI NOR flash), clocks read back from the clock roots, the console
# UART, the linker scripts, NXP's device headers and the hal for each core.
# The board (board/<board>/board.cmake, included first) adds its own
# sources.  Cores are named cm7 (the boot core) and cm4.
#
# For images (cmake/image.cmake), the same interface as every platform:
#   platform_image(target core linker_script)
#   platform_freertos_kernel(target core config_dir)
#   platform_library_settings(target core)
#   PLATFORM_<CORE>_INCLUDE_DIRS
# and the linker scripts CM7_FLASH_LINKER_SCRIPT and CM4_TCM_LINKER_SCRIPT.
#
# The M7 runs at 996 MHz with its MPU and data cache on, and starts the M4
# (cm7/m4_start.c) from a copy of the M4's image it carries
# (platform_carry_m4_image). The M4 runs the io role's USB stacks: TinyUSB's
# ChipIdea ports (PLATFORM_CM4_TINYUSB_SOURCES, _INCLUDE_DIRS) and
# hal::usb (cm4/usb/usb_port.cpp).

set(PLATFORM_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(THIRD_PARTY_DIR "${PROJECT_SOURCE_DIR}/third_party")
set(FREERTOS_DIR "${THIRD_PARTY_DIR}/freertos-kernel")

set(CM7_FLASH_LINKER_SCRIPT "${PLATFORM_DIR}/cm7/MIMXRT1176_cm7_flexspi.ld")
set(CM4_TCM_LINKER_SCRIPT "${PLATFORM_DIR}/cm4/MIMXRT1176_cm4_tcm.ld")

# The core the boot ROM starts; it starts the other.
set(PLATFORM_BOOT_CORE cm7)

#-----------------------------------------------------------
# Device headers: Arm CMSIS-Core(M) and NXP's MIMXRT1176 headers
# (third_party/nxp-device/README.md).
#-----------------------------------------------------------
foreach(core cm7 cm4)
    add_library(device_${core} INTERFACE)
    target_include_directories(device_${core} SYSTEM INTERFACE
        ${THIRD_PARTY_DIR}/cmsis/Core/Include
        ${THIRD_PARTY_DIR}/nxp-device/MIMXRT1176
        ${THIRD_PARTY_DIR}/nxp-device/periph)
    target_compile_definitions(device_${core} INTERFACE CPU_MIMXRT1176DVMAA_${core})
endforeach()

#-----------------------------------------------------------
# Sources and headers per core.
#-----------------------------------------------------------
set(PLATFORM_CM7_INCLUDE_DIRS
    ${PLATFORM_DIR}/include
    ${PLATFORM_DIR}/src                 # gpt_time.hpp
    ${PROJECT_SOURCE_DIR}/common/src    # console_format.hpp
    ${BOARD_INCLUDE_DIRS})

set(PLATFORM_CM4_INCLUDE_DIRS ${PLATFORM_CM7_INCLUDE_DIRS} ${PLATFORM_DIR}/cm4 ${FATFS_INCLUDE_DIRS})

# TinyUSB on the M4: both controllers are ChipIdea, the device with
# TinyUSB's driver, the host with its ChipIdea port and the radio host
# service's fixed EHCI driver.
set(PLATFORM_CM4_TINYUSB_SOURCES
    ${THIRD_PARTY_DIR}/tinyusb/src/portable/chipidea/ci_hs/dcd_ci_hs.c
    ${THIRD_PARTY_DIR}/tinyusb/src/portable/chipidea/ci_hs/hcd_ci_hs.c)
set(PLATFORM_CM4_TINYUSB_INCLUDE_DIRS
    ${PLATFORM_DIR}/cm4/usb)         # tusb_platform_config.h, fsl_device_registers.h stand-in

# Both cores: start-up, time (GPT1) and the core's watchdog (WDOG1 / WDOG2).
set(PLATFORM_COMMON_SOURCES
    ${PLATFORM_DIR}/src/startup_mimxrt1176.c
    ${PLATFORM_DIR}/src/time_gpt.cpp
    ${PLATFORM_DIR}/src/watchdog_wdog.cpp
    ${PLATFORM_DIR}/src/tx_render_mailbox.c
    ${PLATFORM_DIR}/src/rx_shared.cpp)

set(CM7_PLATFORM_SOURCES
    ${PLATFORM_COMMON_SOURCES}
    ${PLATFORM_DIR}/cm7/boot_header.c
    ${PLATFORM_DIR}/cm7/system_mimxrt1176_cm7.c
    ${PLATFORM_DIR}/cm7/clock_cm7.c
    ${PLATFORM_DIR}/cm7/mpu_cm7.c
    ${PLATFORM_DIR}/cm7/m4_start.c
    ${PLATFORM_DIR}/cm7/hal_cm7.cpp
    ${PLATFORM_DIR}/cm7/sdram_semc.c
    ${PROJECT_SOURCE_DIR}/common/src/console_format.cpp
    ${BOARD_SOURCES})

set(CM4_PLATFORM_SOURCES
    ${PLATFORM_COMMON_SOURCES}
    ${PLATFORM_DIR}/cm4/system_mimxrt1176_cm4.c
    ${PLATFORM_DIR}/cm4/hal_cm4.cpp
    ${PLATFORM_DIR}/cm4/m4_log.c
    ${PLATFORM_DIR}/cm4/m4_fault.c
    ${PLATFORM_DIR}/cm4/usb/usb_port.cpp
    ${PROJECT_SOURCE_DIR}/common/src/storage_sd.cpp  # hal::storage: the settings file on the SD card
    ${PROJECT_SOURCE_DIR}/common/src/sd_card.c       # the SD card protocol
    ${PLATFORM_DIR}/src/sd_host_usdhc.c              # uSDHC1, the EVK's microSD slot
    ${FATFS_SOURCES}                                 # FatFs (the card is exFAT)
    ${BOARD_SOURCES})

#-----------------------------------------------------------
# Functions.
#-----------------------------------------------------------

function(platform_library_settings target core)
    if(core STREQUAL "cm7")
        target_cpu_cm7(${target})
    elseif(core STREQUAL "cm4")
        target_cpu_cm4(${target})
    else()
        message(FATAL_ERROR "imxrt1170: no core '${core}' (cm7, cm4)")
    endif()

    target_link_libraries(${target} PUBLIC device_${core})
endfunction()

# Both cores use the ARM_CM4F port: the RT1176's M7 is not an r0p1 part, the
# only one that needs the ARM_CM7/r0p1 port.
function(platform_freertos_kernel target core config_dir)
    set(port ${FREERTOS_DIR}/portable/GCC/ARM_CM4F)
    add_library(${target} STATIC
        ${FREERTOS_DIR}/tasks.c
        ${FREERTOS_DIR}/queue.c
        ${FREERTOS_DIR}/list.c
        ${FREERTOS_DIR}/timers.c
        ${FREERTOS_DIR}/event_groups.c
        ${FREERTOS_DIR}/stream_buffer.c
        ${FREERTOS_DIR}/portable/MemMang/heap_4.c
        ${port}/port.c)
    target_include_directories(${target} SYSTEM PUBLIC ${FREERTOS_DIR}/include ${port} ${config_dir})
    platform_library_settings(${target} ${core})
endfunction()

function(platform_image target core linker_script)
    if(core STREQUAL "cm7")
        add_executable(${target} ${CM7_PLATFORM_SOURCES})
        target_include_directories(${target} PRIVATE ${PLATFORM_CM7_INCLUDE_DIRS})
    elseif(core STREQUAL "cm4")
        add_executable(${target} ${CM4_PLATFORM_SOURCES})
        target_include_directories(${target} PRIVATE ${PLATFORM_CM4_INCLUDE_DIRS})
        # The M4's own code is -Og in Debug (still debuggable), as on the
        # DK1: at -O0 it outgrows the M4's TCM, and the library code it
        # pulls in needs abort().
        target_compile_options(${target} PRIVATE $<$<CONFIG:Debug>:-Og>)
        target_compile_definitions(${target} PRIVATE STORAGE_SD_FATFS=1)
    else()
        message(FATAL_ERROR "imxrt1170: no core '${core}' (cm7, cm4)")
    endif()

    set_target_properties(${target} PROPERTIES
        SUFFIX ".elf"
        LINK_DEPENDS "${linker_script}")
    platform_library_settings(${target} ${core})
    target_compile_options(${target} PRIVATE
        $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Wno-unused-parameter>)
    target_link_options(${target} PRIVATE
        -T${linker_script}
        -Wl,-Map=$<TARGET_FILE_DIR:${target}>/${target}.map
        -Wl,--print-memory-usage
        -Wl,--no-warn-rwx-segments)

    if(core STREQUAL PLATFORM_BOOT_CORE)
        set(boot_core ON)
    else()
        set(boot_core OFF)
    endif()

    set_target_properties(${target} PROPERTIES IMAGE_CORE ${core} IMAGE_BOOT_CORE ${boot_core})

    # .bin: for the M7, the flash contents from 0x30000000 (what a debug
    # probe or the ROM's serial downloader programs); .hex alongside.  For
    # the M4, its two parts for the M7 to carry (platform_carry_m4_image).
    if(core STREQUAL "cm4")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_OBJCOPY} -O binary -j .isr_vector -j .text -j .ARM.exidx -j .init_array
                    $<TARGET_FILE:${target}> $<TARGET_FILE_DIR:${target}>/${target}_itcm.bin
            COMMAND ${CMAKE_OBJCOPY} -O binary -j .text_ocram -j .data
                    $<TARGET_FILE:${target}> $<TARGET_FILE_DIR:${target}>/${target}_ocram.bin
            BYPRODUCTS ${CMAKE_BINARY_DIR}/${target}_itcm.bin ${CMAKE_BINARY_DIR}/${target}_ocram.bin
            VERBATIM)
    endif()

    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${target}> $<TARGET_FILE_DIR:${target}>/${target}.bin
        COMMAND ${CMAKE_OBJCOPY} -O ihex $<TARGET_FILE:${target}> $<TARGET_FILE_DIR:${target}>/${target}.hex
        COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${target}>
        VERBATIM)
endfunction()

# The M7's image carries the M4's (cm7/m4_image.S): built after it, and
# again whenever it changes.  The board calls this once both images exist.
function(platform_carry_m4_image cm7_target cm4_target)
    set(bins ${CMAKE_BINARY_DIR}/${cm4_target}_itcm.bin ${CMAKE_BINARY_DIR}/${cm4_target}_ocram.bin)
    set(source ${PLATFORM_DIR}/cm7/m4_image.S)
    target_sources(${cm7_target} PRIVATE ${source})
    set_source_files_properties(${source} TARGET_DIRECTORY ${cm7_target} PROPERTIES
        OBJECT_DEPENDS "${bins}"
        INCLUDE_DIRECTORIES ${CMAKE_BINARY_DIR})
    add_dependencies(${cm7_target} ${cm4_target})
endfunction()
