# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The ALE station's host tests: station.cpp and station_link.cpp, as the
# control role builds them, run on the PC against a fake radio service and a
# fake render mailbox.  The link protocol is modem-core-full's own
# Ale2GLinkStation, from the same source list the image uses
# (cmake/modem_core.cmake), so the station is tested against the core it ships
# with.  The Settings record, its store and the wire's writer and reader are
# the image's own sources too (settings_tests.cpp), with a card in memory.
# No board, no radio, no port.
#
# Configure this directory by itself, with any C++23 host compiler:
#
#     cmake -S services/ale_station/tests -B build/ale-station-tests -G Ninja
#     cmake --build build/ale-station-tests
#     ctest --test-dir build/ale-station-tests --output-on-failure
cmake_minimum_required(VERSION 3.25)
project(AleStationHostTests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(FIRMWARE_DIR "${CMAKE_CURRENT_LIST_DIR}/../../..")
include("${FIRMWARE_DIR}/cmake/modem_core.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/../sources.cmake")

# Catch2, fixed to one release by commit and built without exceptions, as
# modem-terminal fetches it.
include(FetchContent)
set(CATCH_CONFIG_DISABLE_EXCEPTIONS ON CACHE BOOL "Build Catch2 without exceptions, like the firmware" FORCE)
FetchContent_Declare(Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG 317ac1ed4c0bb6e6b91eafc817e05c488feffcb3 # v3.16.0
    SYSTEM)
FetchContent_MakeAvailable(Catch2)
list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
include(Catch)
enable_testing()

add_executable(ale_station_tests
    settings_tests.cpp
    station_tests.cpp
    "${ALE_STATION_DIR}/ale1_wire.cpp"
    "${ALE_STATION_DIR}/render_client.cpp"
    "${ALE_STATION_DIR}/settings.cpp"
    "${ALE_STATION_DIR}/settings_store.cpp"
    "${ALE_STATION_DIR}/station.cpp"
    "${ALE_STATION_DIR}/station_link.cpp"
    ${MODEM_CORE_LINK_SOURCES}
    # ale_frame.cpp's frame encoder names the word coder. The image's linker
    # drops that unused encoder (--gc-sections); a host linker keeps it, so
    # the word coder and its Golay code are linked here.
    "${MODEM_CORE_DIR}/modem/m141/fec/golay.cpp"
    "${MODEM_CORE_DIR}/modem/m141/fec/word_coding.cpp")
target_include_directories(ale_station_tests PRIVATE
    ${ALE_STATION_INCLUDE_DIRS}
    "${FIRMWARE_DIR}/common/include"
    "${MODEM_CORE_DIR}")
# The station as both boards build it: it hears receptions, so it makes calls.
target_compile_definitions(ale_station_tests PRIVATE CONTROL_RECEPTIONS=1)
if(NOT MSVC)
    target_compile_options(ale_station_tests PRIVATE -Wall -Wextra -fno-exceptions -fno-rtti -ffp-contract=off)
endif()
if(MINGW)
    # No dependence on which MinGW runtime DLLs the PATH finds first.
    target_link_options(ale_station_tests PRIVATE -static)
endif()
target_link_libraries(ale_station_tests PRIVATE Catch2::Catch2WithMain)
catch_discover_tests(ale_station_tests TEST_PREFIX "ale-station: ")
