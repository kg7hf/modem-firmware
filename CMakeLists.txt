# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.22)

# Modem firmware.  Configure with a board's preset, which sets the board and
# the toolchain file:
#   cmake --preset dk1-debug
#   cmake --build --preset dk1-debug
#
# Layout (README.md):
#   board/<board>/      what is particular to one board: its images (which
#                       role runs on which core) and their FreeRTOS
#                       configurations; picks the platform
#   platform/<chip>/    chip support: start-up, clocks, MMU, DDR, SD, UART,
#                       linker scripts, the hal for each core
#   roles/<role>/       one application per job: control, io, (later) modem
#   services/           portable code shared by the roles (no chip headers)
#   common/             portable code and interfaces: include/hal/ (what the
#                       roles program against), src/image_main.cpp
#   cmake/              toolchain, CPU flags, image composition (modem_image)
#   boot/<platform>/    the boot stages and card tools for MPU platforms
#   third_party/        CMSIS, FreeRTOS, TinyUSB
#
# Every image lands in the build folder itself (build/<preset>/<image>.elf,
# .bin, .stm32), whichever subfolder defines it.
project(modem_firmware VERSION 0.1.0 LANGUAGES C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)          # gnu11: statement expressions, inline asm
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# New code is C++ (C stays only where the code is third-party or not yet
# migrated).  Every C++ file is ours, so the strict warning set applies to
# all of them; vendor and kernel headers come in as SYSTEM includes.
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-Wall$<SEMICOLON>-Wextra$<SEMICOLON>-Wpedantic$<SEMICOLON>-Wconversion$<SEMICOLON>-Wsign-conversion$<SEMICOLON>-Werror>)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

find_package(Python3 COMPONENTS Interpreter)

if(NOT Python3_Interpreter_FOUND)
    message(WARNING "Python 3 not found: the SD card boot image (.stm32) and the card writer are not built")
endif()

# Each image sets its own CPU flags (the toolchain file is CPU-neutral).
include(cmake/cpu_flags.cmake)
include(cmake/fatfs.cmake)
include(cmake/firmware_version.cmake)

# The portable interface the roles program against (common/include/hal,
# included as "hal/...").
add_library(hal_api INTERFACE)
target_include_directories(hal_api INTERFACE ${PROJECT_SOURCE_DIR}/common/include)

# The board, then the chip it is built on.
set(BOARD "stm32mp157d-dk1" CACHE STRING "Board to build for (a folder under board/)")

if(NOT EXISTS "${PROJECT_SOURCE_DIR}/board/${BOARD}/board.cmake")
    message(FATAL_ERROR "BOARD=${BOARD}: no board/${BOARD}/board.cmake")
endif()

include(board/${BOARD}/board.cmake)
include(platform/${BOARD_PLATFORM}/platform.cmake)

# The roles (each defines role_<role>_attach) and image composition.
include(roles/control/role.cmake)
include(roles/io/role.cmake)
include(roles/modem/role.cmake)
include(cmake/osfw.cmake)
include(cmake/image.cmake)

# The board's images, then the boot stages that carry them (MPU platforms).
add_subdirectory(board/${BOARD})

if(EXISTS "${PROJECT_SOURCE_DIR}/boot/${BOARD_PLATFORM}/CMakeLists.txt")
    add_subdirectory(boot/${BOARD_PLATFORM})
endif()
