# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# CMake toolchain file: arm-none-eabi GCC for the STM32MP157.
#
# CPU-neutral: the build holds images for two different cores (Cortex-A7 and
# Cortex-M4), so each image sets its own CPU flags (cmake/cpu_flags.cmake).
# Only flags common to every image are set here.
#
# The compiler is found, in order, in:
#   1. ARM_GCC_DIR (CMake cache variable or environment variable)
#   2. the PATH
#   3. the GNU Tools for STM32 bundled with STM32CubeIDE in its default
#      Windows location (C:/ST/STM32CubeIDE_*)

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR arm)

if(NOT ARM_GCC_DIR AND DEFINED ENV{ARM_GCC_DIR})
    set(ARM_GCC_DIR "$ENV{ARM_GCC_DIR}")
endif()

file(GLOB _cubeide_gcc_dirs
    "C:/ST/STM32CubeIDE_*/STM32CubeIDE/plugins/com.st.stm32cube.ide.mcu.externaltools.gnu-tools-for-stm32.*/tools/bin")
list(SORT _cubeide_gcc_dirs ORDER DESCENDING)

find_program(ARM_GCC arm-none-eabi-gcc
    HINTS ${ARM_GCC_DIR}
    PATHS ${_cubeide_gcc_dirs}
    REQUIRED)
get_filename_component(ARM_GCC_DIR "${ARM_GCC}" DIRECTORY CACHE)

if(CMAKE_HOST_WIN32)
    set(_exe ".exe")
else()
    set(_exe "")
endif()

set(CMAKE_C_COMPILER   "${ARM_GCC_DIR}/arm-none-eabi-gcc${_exe}")
set(CMAKE_CXX_COMPILER "${ARM_GCC_DIR}/arm-none-eabi-g++${_exe}")
set(CMAKE_ASM_COMPILER "${ARM_GCC_DIR}/arm-none-eabi-gcc${_exe}")
set(CMAKE_OBJCOPY      "${ARM_GCC_DIR}/arm-none-eabi-objcopy${_exe}" CACHE FILEPATH "")
set(CMAKE_SIZE         "${ARM_GCC_DIR}/arm-none-eabi-size${_exe}" CACHE FILEPATH "")

# Bare metal: test-compile to a static library, never try to link a host
# program.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(CMAKE_C_FLAGS_INIT   "-ffunction-sections -fdata-sections -fno-common")
# C++: no exceptions, no RTTI (the project's departures from the C++ Core
# Guidelines), no thread-safe static guards (the RTOS owns concurrency; a
# function-local static that needs one is a design error) and no atexit
# registration (firmware never exits).
set(CMAKE_CXX_FLAGS_INIT "-ffunction-sections -fdata-sections -fno-common -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-nostartfiles --specs=nano.specs -Wl,--gc-sections")

set(CMAKE_C_FLAGS_DEBUG_INIT     "-O0 -g3")
set(CMAKE_CXX_FLAGS_DEBUG_INIT   "-O0 -g3")
set(CMAKE_ASM_FLAGS_DEBUG_INIT   "-g3")

# Release: the per-configuration flags are set outright.  CMake's GNU module
# appends its own "-O3 -DNDEBUG" to CMAKE_<LANG>_FLAGS_RELEASE_INIT, so an
# _INIT value of "-O2" ended up as "-O2 -g -O3 -DNDEBUG" (-O3 won).  A cache
# value set here is the one CMake keeps.  Images may still choose their own
# level per target (roles/io builds its libraries for size).
set(CMAKE_C_FLAGS_RELEASE   "-O2 -g -DNDEBUG" CACHE STRING "C flags for Release builds")
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -g -DNDEBUG" CACHE STRING "C++ flags for Release builds")
set(CMAKE_ASM_FLAGS_RELEASE "-g"              CACHE STRING "ASM flags for Release builds")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
