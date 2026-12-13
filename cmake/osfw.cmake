# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# os-frameworks (externals/os-frameworks): the supervised task framework the
# roles move onto.
#
# The framework's own CMake builds osfw::runtime and osfw::freertos once per
# build, for one kernel target and the toolchain file's CPU.  This firmware
# builds images for several cores in one build (an A7 and an M4, an M7 and
# an M4), each with its own kernel and FreeRTOSConfig.h.  So each image
# compiles the framework's sources itself, with that image's CPU flags and
# kernel: osfw_attach(image).  The source list mirrors the framework's
# CMakeLists.txt (osfw_runtime and osfw_freertos); keep it in step when the
# dependency moves. The framework now offers a per-image helper; adopting
# it is a separate change, so this package preserves the current source list.
#
# The FreeRTOS adapter needs, in the image's FreeRTOSConfig.h: static
# allocation (dynamic may stay on), task notifications with index 0 free for
# the task pump, event groups, and a single-core kernel.  The framework
# allocates nothing from the heap.

set(OSFW_DIR "${PROJECT_SOURCE_DIR}/externals/os-frameworks")

if(NOT EXISTS "${OSFW_DIR}/include/osfw/task.hpp")
    message(FATAL_ERROR "externals/os-frameworks is missing: run git submodule update --init")
endif()

set(OSFW_SOURCES
    ${OSFW_DIR}/src/task_config.cpp
    ${OSFW_DIR}/src/task.cpp
    ${OSFW_DIR}/src/supervision.cpp
    ${OSFW_DIR}/src/operation.cpp
    ${OSFW_DIR}/src/subscription.cpp
    ${OSFW_DIR}/adapters/freertos/src/storage.cpp)

set(OSFW_INCLUDE_DIRS
    ${OSFW_DIR}/include
    ${OSFW_DIR}/adapters/freertos/include)

function(osfw_attach image)
    target_sources(${image} PRIVATE ${OSFW_SOURCES})

    # Debug builds compile the framework's own sources at -Og: at -O0 its
    # std::expected plumbing triples in size, and the DK1's SYSRAM image does
    # not fit.  The image's own code stays at -O0.
    set_source_files_properties(${OSFW_SOURCES} TARGET_DIRECTORY ${image}
        PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Debug>:-Og>")
    target_include_directories(${image} PRIVATE ${OSFW_INCLUDE_DIRS})
endfunction()
