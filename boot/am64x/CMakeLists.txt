# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Boot for the AM64x (TI's bootloader as stage 1; see README.md).
#
#   r5f_selftest            bare-metal self-test on R5FSS0-0 (selftest/): the
#                           chip report, warm reset on command; it grows into
#                           the clock, DDR and OSPI checks of the bring-up
#   r5f_selftest.appimage   the same, as the application image TI's
#                           bootloader loads (tools/make_appimage.py)
#
# tools/uart_load.py sends TI's UART bootloader and an application image to
# the boot ROM over J11.

set(BOOT_TOOLS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tools")
set(SELFTEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/selftest")
set(SELFTEST_LINKER_SCRIPT "${SELFTEST_DIR}/r5f_selftest.ld")

#-----------------------------------------------------------
# The probes the self-test starts on the other cores (selftest/cores.cpp),
# carried in its image as binaries (selftest/probe_images.S).
#-----------------------------------------------------------

# M4F: the same arm-none-eabi GCC, Cortex-M4 flags, linked for its IRAM.
set(M4F_PROBE_DIR "${SELFTEST_DIR}/m4f_probe")
set(M4F_PROBE_BIN "${CMAKE_BINARY_DIR}/m4f_probe.bin")
add_executable(m4f_probe ${M4F_PROBE_DIR}/m4f_probe.cpp)
target_cpu_cm4(m4f_probe)
target_include_directories(m4f_probe PRIVATE ${SELFTEST_DIR})
target_compile_options(m4f_probe PRIVATE -O2 -ffreestanding -fno-exceptions -fno-rtti)
target_link_options(m4f_probe PRIVATE -T${M4F_PROBE_DIR}/m4f_probe.ld -nostdlib)
set_target_properties(m4f_probe PROPERTIES SUFFIX ".elf" LINK_DEPENDS "${M4F_PROBE_DIR}/m4f_probe.ld")
add_custom_command(TARGET m4f_probe POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:m4f_probe> ${M4F_PROBE_BIN}
    BYPRODUCTS ${M4F_PROBE_BIN}
    VERBATIM)

# A53: AArch64, built with the installed LLVM (clang, ld.lld, llvm-objcopy):
# the arm-none-eabi GCC has no AArch64 target.
set(A53_PROBE_DIR "${SELFTEST_DIR}/a53_probe")
set(A53_PROBE_BIN "${CMAKE_BINARY_DIR}/a53_probe.bin")
find_program(LLVM_CLANG clang)
find_program(LLVM_LLD ld.lld)
find_program(LLVM_OBJCOPY llvm-objcopy)

if(NOT LLVM_CLANG OR NOT LLVM_LLD OR NOT LLVM_OBJCOPY)
    message(FATAL_ERROR "boot/am64x: the A53 probe needs clang, ld.lld and llvm-objcopy on the PATH")
endif()

# <cstdint> for the probe: clang has no C++ library for bare-metal AArch64,
# only its freestanding C headers.  Written here rather than kept as an
# extensionless file in the tree: the types the probe and probe_mailbox.hpp use.
set(A53_PROBE_INCLUDE "${CMAKE_BINARY_DIR}/a53_probe_include")
file(WRITE "${A53_PROBE_INCLUDE}/cstdint" [=[
#pragma once
#include <stdint.h>
namespace std
{
using ::int32_t;
using ::int64_t;
using ::uint8_t;
using ::uint16_t;
using ::uint32_t;
using ::uint64_t;
using ::uintptr_t;
} // namespace std
]=])

set(A53_FLAGS --target=aarch64-none-elf -mcpu=cortex-a53 -mgeneral-regs-only -ffreestanding -fno-exceptions -fno-rtti
    -fno-stack-protector -O2 -std=c++20 -nostdinc++ -I${A53_PROBE_INCLUDE} -I${SELFTEST_DIR})
add_custom_command(OUTPUT ${A53_PROBE_BIN}
    COMMAND ${LLVM_CLANG} ${A53_FLAGS} -c ${A53_PROBE_DIR}/a53_probe.cpp -o a53_probe.o
    COMMAND ${LLVM_CLANG} --target=aarch64-none-elf -mcpu=cortex-a53 -c ${A53_PROBE_DIR}/a53_entry.S -o a53_entry.o
    COMMAND ${LLVM_LLD} -m aarch64elf -T ${A53_PROBE_DIR}/a53_probe.ld -o a53_probe.elf a53_entry.o a53_probe.o
    COMMAND ${LLVM_OBJCOPY} -O binary a53_probe.elf ${A53_PROBE_BIN}
    DEPENDS ${A53_PROBE_DIR}/a53_probe.cpp ${A53_PROBE_DIR}/a53_entry.S ${A53_PROBE_DIR}/a53_probe.ld ${SELFTEST_DIR}/probe_mailbox.hpp
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    COMMENT "A53 probe (clang, AArch64)"
    VERBATIM)
add_custom_target(a53_probe DEPENDS ${A53_PROBE_BIN})

add_executable(r5f_selftest
    ${SELFTEST_DIR}/r5f_startup.S
    ${SELFTEST_DIR}/selftest.cpp
    ${SELFTEST_DIR}/ospi_nor.cpp
    ${PLATFORM_DIR}/r5f/ti_sci.cpp
    ${PLATFORM_DIR}/r5f/r5f_mpu.cpp
    ${SELFTEST_DIR}/ddr_test.cpp
    ${SELFTEST_DIR}/cores.cpp
    ${SELFTEST_DIR}/probe_images.S
    ${PROJECT_SOURCE_DIR}/common/src/console_format.cpp)

platform_library_settings(r5f_selftest r5f0_0)
target_include_directories(r5f_selftest PRIVATE ${PROJECT_SOURCE_DIR}/common/src ${PLATFORM_DIR}/r5f "${firmware_version_dir}")
add_dependencies(r5f_selftest firmware_version)
set_target_properties(r5f_selftest PROPERTIES
    SUFFIX ".elf"
    LINK_DEPENDS "${SELFTEST_LINKER_SCRIPT}")
target_compile_options(r5f_selftest PRIVATE
    -ffreestanding
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti -fno-threadsafe-statics>)
target_link_options(r5f_selftest PRIVATE
    -T${SELFTEST_LINKER_SCRIPT}     # the toolchain file adds -nostartfiles and newlib-nano
    --specs=nosys.specs
    -Wl,-Map=$<TARGET_FILE_DIR:r5f_selftest>/r5f_selftest.map
    -Wl,--print-memory-usage
    -Wl,--no-warn-rwx-segments)

# The probe binaries, found by .incbin in the build folder.
add_dependencies(r5f_selftest m4f_probe a53_probe)
set_source_files_properties(${SELFTEST_DIR}/probe_images.S PROPERTIES
    OBJECT_DEPENDS "${M4F_PROBE_BIN};${A53_PROBE_BIN}"
    INCLUDE_DIRECTORIES ${CMAKE_BINARY_DIR})

# The DDR test and bandwidth loops at -O2 in every configuration: the rates
# measure the memory, not -O0 loop overhead (the later -O2 wins).
set_source_files_properties(${SELFTEST_DIR}/ddr_test.cpp PROPERTIES COMPILE_OPTIONS -O2)

add_custom_command(TARGET r5f_selftest POST_BUILD
    COMMAND ${CMAKE_SIZE} $<TARGET_FILE:r5f_selftest>
    VERBATIM)

if(Python3_Interpreter_FOUND)
    add_custom_command(TARGET r5f_selftest POST_BUILD
        COMMAND ${Python3_EXECUTABLE} ${BOOT_TOOLS_DIR}/make_appimage.py
            $<TARGET_FILE_DIR:r5f_selftest>/r5f_selftest.appimage
            $<TARGET_FILE:r5f_selftest>@r5f0_0
        VERBATIM)
endif()
