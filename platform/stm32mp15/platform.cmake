# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Platform: the STM32MP15 chip (two Cortex-A7 cores and a Cortex-M4).
#
# Chip support only: start-up code, clocks, MMU, GIC, DDR controller, SD/MMC,
# the console UART, the linker scripts, the CMSIS device headers and the hal
# for each core.  The board (board/<board>/board.cmake, included first) adds
# its own sources.  Cores are named ca7 (either A7) and cm4.
#
# For images (cmake/image.cmake):
#   platform_image(target core linker_script)
#       an executable for one core: start-up, chip and board code, the hal,
#       link settings, .bin; sets the IMAGE_CORE and IMAGE_BOOT_CORE target
#       properties.  The boot core (ca7) starts the M4 from the image stage 1
#       left in the DDR (include/m4_image.h); the cm4 image's cm4.bin and
#       cm4_sram2.bin go into cm4.m4img (boot/stm32mp15).
#   platform_freertos_kernel(target core config_dir)
#       the FreeRTOS kernel for one core, with one FreeRTOSConfig.h.
#   platform_library_settings(target core)
#       CPU flags and device headers for a library built for one core.
#   PLATFORM_<CORE>_INCLUDE_DIRS, PLATFORM_CM4_TINYUSB_SOURCES,
#   PLATFORM_CM4_TINYUSB_INCLUDE_DIRS
#
# For boot images (boot/stm32mp15):
#   cmsis_ca7, CA7_PLATFORM_SOURCES, ca7_image_settings(target linker_script),
#   CA7_SYSRAM_LINKER_SCRIPT, CA7_DDR_LINKER_SCRIPT

set(PLATFORM_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(THIRD_PARTY_DIR "${PROJECT_SOURCE_DIR}/third_party")
set(FREERTOS_DIR "${THIRD_PARTY_DIR}/freertos-kernel")

set(CA7_SYSRAM_LINKER_SCRIPT "${PLATFORM_DIR}/ca7/STM32MP157DXX_CA7_SYSRAM.ld")
set(CA7_DDR_LINKER_SCRIPT "${PLATFORM_DIR}/ca7/STM32MP157DXX_CA7_DDR.ld")
set(CM4_LINKER_SCRIPT "${PLATFORM_DIR}/cm4/STM32MP157DXX_CM4.ld")

# The core that boots first and starts the others.
set(PLATFORM_BOOT_CORE ca7)

#-----------------------------------------------------------
# CMSIS: Arm CMSIS-Core(A) / CMSIS-Core(M) and the ST STM32MP1 device headers.
#-----------------------------------------------------------
add_library(cmsis_ca7 INTERFACE)
target_include_directories(cmsis_ca7 SYSTEM INTERFACE
    ${THIRD_PARTY_DIR}/cmsis/Core_A/Include
    ${THIRD_PARTY_DIR}/cmsis/Device/ST/STM32MP1xx/Include
    ${PLATFORM_DIR}/ca7/include)    # system_stm32mp1xx_A7.h
target_compile_definitions(cmsis_ca7 INTERFACE
    STM32MP157Dxx
    CORE_CA7)

add_library(cmsis_cm4 INTERFACE)
target_include_directories(cmsis_cm4 SYSTEM INTERFACE
    ${THIRD_PARTY_DIR}/cmsis/Core/Include
    ${THIRD_PARTY_DIR}/cmsis/Device/ST/STM32MP1xx/Include)
target_compile_definitions(cmsis_cm4 INTERFACE
    STM32MP157Dxx
    CORE_CM4)

#-----------------------------------------------------------
# Sources and headers per core.
#-----------------------------------------------------------

# Chip and board code in every A7 image, boot images included.
set(CA7_PLATFORM_SOURCES
    ${PLATFORM_DIR}/ca7/startup/startup_stm32mp157dxx_ca7.S
    ${PLATFORM_DIR}/ca7/src/system_stm32mp1xx_A7.c
    ${PLATFORM_DIR}/ca7/src/mmu_stm32mp1xx.c
    ${PLATFORM_DIR}/ca7/src/clock_stm32mp1xx.c
    ${PLATFORM_DIR}/ca7/src/gic.c
    ${PLATFORM_DIR}/ca7/src/console.c
    ${BOARD_CA7_SOURCES})

set(PLATFORM_CA7_INCLUDE_DIRS
    ${PLATFORM_DIR}/ca7/include
    ${PLATFORM_DIR}/include          # memory map, A7-to-M4 hand-off
    ${BOARD_INCLUDE_DIRS})

# The hal on the A7 boot core: the FreeRTOS glue (tick, console lock), and
# the M4's start and log relay.
set(CA7_HAL_SOURCES
    ${PLATFORM_DIR}/ca7/src/hal_ca7.cpp
    ${PLATFORM_DIR}/ca7/src/console_lock.c
    ${PLATFORM_DIR}/ca7/src/freertos_tick.c
    ${PLATFORM_DIR}/ca7/src/m4_control.c
    ${PLATFORM_DIR}/src/tx_render_mailbox.c
    ${PLATFORM_DIR}/src/rx_shared.cpp
    ${BOARD_CA7_HAL_SOURCES})

# Chip code and the hal in the M4 image.
set(CM4_PLATFORM_SOURCES
    ${PLATFORM_DIR}/cm4/startup/startup_stm32mp157dxx_cm4.c
    ${PLATFORM_DIR}/cm4/src/system_stm32mp1xx_cm4.c
    ${PLATFORM_DIR}/cm4/src/m4_log.c
    ${PLATFORM_DIR}/src/tx_render_mailbox.c
    ${PLATFORM_DIR}/src/rx_shared.cpp
    ${PLATFORM_DIR}/cm4/src/hal_cm4.cpp
    ${PROJECT_SOURCE_DIR}/common/src/storage_sd.cpp  # hal::storage: the settings file (or "config")
    ${PROJECT_SOURCE_DIR}/common/src/sd_card.c       # the SD card protocol, as stage 1's
    ${PLATFORM_DIR}/ca7/src/sd_host_sdmmc.c          # SDMMC1, the same host driver as stage 1
    ${FATFS_SOURCES}                                 # FatFs: the card's "data" volume
    ${PLATFORM_DIR}/cm4/usb/usb_port.cpp)

set(PLATFORM_CM4_INCLUDE_DIRS
    ${PLATFORM_DIR}/cm4/include
    ${PLATFORM_DIR}/include)         # memory map, A7-to-M4 hand-off

# TinyUSB on the M4: the OTG is a DWC2 (device), the USBH an EHCI (host,
# with the radio host service's fixed EHCI driver and this chip port).
set(PLATFORM_CM4_TINYUSB_SOURCES
    ${THIRD_PARTY_DIR}/tinyusb/src/portable/synopsys/dwc2/dcd_dwc2.c
    ${THIRD_PARTY_DIR}/tinyusb/src/portable/synopsys/dwc2/dwc2_common.c
    ${PLATFORM_DIR}/cm4/usb/hcd_stm32mp1_ehci.c)
set(PLATFORM_CM4_TINYUSB_INCLUDE_DIRS
    ${PLATFORM_DIR}/cm4/usb)         # tusb_platform_config.h, stm32h7xx.h stand-in

#-----------------------------------------------------------
# Functions.
#-----------------------------------------------------------

function(platform_library_settings target core)
    if(core STREQUAL "ca7")
        target_cpu_ca7(${target})
        target_link_libraries(${target} PUBLIC cmsis_ca7)
    elseif(core STREQUAL "cm4")
        target_cpu_cm4(${target})
        target_link_libraries(${target} PUBLIC cmsis_cm4)
    else()
        message(FATAL_ERROR "stm32mp15: no core '${core}' (ca7, cm4)")
    endif()
endfunction()

# The kernel sources plus the core's port.  The M4's kernel is built for
# size in every configuration: at -O0 the M4's stacks do not fit RETRAM.
function(platform_freertos_kernel target core config_dir)
    set(sources
        ${FREERTOS_DIR}/tasks.c
        ${FREERTOS_DIR}/queue.c
        ${FREERTOS_DIR}/list.c
        ${FREERTOS_DIR}/timers.c
        ${FREERTOS_DIR}/event_groups.c
        ${FREERTOS_DIR}/stream_buffer.c
        ${FREERTOS_DIR}/portable/MemMang/heap_4.c)

    if(core STREQUAL "ca7")
        set(port ${FREERTOS_DIR}/portable/GCC/ARM_CA9)
        list(APPEND sources ${port}/port.c ${port}/portASM.S)
    elseif(core STREQUAL "cm4")
        set(port ${FREERTOS_DIR}/portable/GCC/ARM_CM4F)
        list(APPEND sources ${port}/port.c)
    else()
        message(FATAL_ERROR "stm32mp15: no FreeRTOS port for core '${core}'")
    endif()

    add_library(${target} STATIC ${sources})
    target_include_directories(${target} SYSTEM PUBLIC ${FREERTOS_DIR}/include ${port} ${config_dir})
    platform_library_settings(${target} ${core})

    if(core STREQUAL "cm4")
        target_compile_options(${target} PRIVATE -Os)
    endif()
endfunction()

# A7 image settings, shared with the boot images (stage 1, card writers).
function(ca7_image_settings target linker_script)
    set_target_properties(${target} PROPERTIES
        SUFFIX ".elf"
        LINK_DEPENDS "${linker_script}")
    target_cpu_ca7(${target})
    target_include_directories(${target} PRIVATE ${PLATFORM_CA7_INCLUDE_DIRS})
    target_compile_options(${target} PRIVATE
        $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Wno-unused-parameter>)
    target_link_options(${target} PRIVATE
        -T${linker_script}
        -Wl,-Map=$<TARGET_FILE_DIR:${target}>/${target}.map
        -Wl,--print-memory-usage
        -Wl,--no-warn-rwx-segments)
endfunction()

function(platform_image target core linker_script)
    if(core STREQUAL "ca7")
        add_executable(${target} ${CA7_PLATFORM_SOURCES} ${CA7_HAL_SOURCES})
        ca7_image_settings(${target} ${linker_script})
        target_link_libraries(${target} PRIVATE cmsis_ca7)

        # The A7's own code is -Og in Debug (still debuggable), as the M4's.
        target_compile_options(${target} PRIVATE $<$<CONFIG:Debug>:-Og>)
    elseif(core STREQUAL "cm4")
        add_executable(${target} ${CM4_PLATFORM_SOURCES})
        set_target_properties(${target} PROPERTIES
            SUFFIX ".elf"
            LINK_DEPENDS "${linker_script}")
        target_cpu_cm4(${target})
        target_include_directories(${target} PRIVATE ${PLATFORM_CM4_INCLUDE_DIRS} ${FATFS_INCLUDE_DIRS})
        # The settings file on the card's FAT32 "data" volume.
        target_compile_definitions(${target} PRIVATE STORAGE_SD_FATFS=1)
        # RETRAM is 64 KB: the M4's own code is -Og in Debug (still
        # debuggable), the toolchain's -O2 in Release.
        target_compile_options(${target} PRIVATE
            $<$<CONFIG:Debug>:-Og>
            $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Wno-unused-parameter>)
        target_link_libraries(${target} PRIVATE cmsis_cm4)
        target_link_options(${target} PRIVATE
            -T${linker_script}
            -Wl,-Map=$<TARGET_FILE_DIR:${target}>/${target}.map
            -Wl,--print-memory-usage
            -Wl,--no-warn-rwx-segments)
    else()
        message(FATAL_ERROR "stm32mp15: no core '${core}' (ca7, cm4)")
    endif()

    if(core STREQUAL PLATFORM_BOOT_CORE)
        set(boot_core ON)
    else()
        set(boot_core OFF)
    endif()

    set_target_properties(${target} PROPERTIES IMAGE_CORE ${core} IMAGE_BOOT_CORE ${boot_core})

    if(core STREQUAL "cm4")
        # Two load images, one per memory (cm4/STM32MP157DXX_CM4.ld): RETRAM
        # (cm4.bin) and SRAM2 (cm4_sram2.bin).  The A7 copies both.
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_OBJCOPY} -O binary -j .isr_vector -j .text -j .ARM.exidx -j .init_array
                $<TARGET_FILE:${target}> $<TARGET_FILE_DIR:${target}>/${target}.bin
            COMMAND ${CMAKE_OBJCOPY} -O binary -j .text_sram2 -j .data
                $<TARGET_FILE:${target}> $<TARGET_FILE_DIR:${target}>/${target}_sram2.bin
            COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${target}>
            VERBATIM)
    else()
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${target}> $<TARGET_FILE_DIR:${target}>/${target}.bin
            COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${target}>
            VERBATIM)
    endif()
endfunction()
