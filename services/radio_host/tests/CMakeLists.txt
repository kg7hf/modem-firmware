# Copyright (C) 2026 Paul R. Decker. SPDX-License-Identifier: GPL-3.0-or-later
# Actual radio service and OS framework; only hardware and task storage are doubled.
cmake_minimum_required(VERSION 3.25)
project(RadioServiceHostTests LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(FIRMWARE_DIR "${CMAKE_CURRENT_LIST_DIR}/../../..")
add_subdirectory("${FIRMWARE_DIR}/externals/os-frameworks" osfw)
include(FetchContent)
set(CATCH_CONFIG_DISABLE_EXCEPTIONS ON CACHE BOOL "Firmware has no exceptions" FORCE)
FetchContent_Declare(Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG 317ac1ed4c0bb6e6b91eafc817e05c488feffcb3 SYSTEM)
FetchContent_MakeAvailable(Catch2)
list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
include(Catch)
enable_testing()
add_executable(radio_service_tests radio_service_tests.cpp
    "${FIRMWARE_DIR}/services/radio_host/radio/radio_service.cpp"
    "${FIRMWARE_DIR}/common/src/radio_tuner.cpp")
target_include_directories(radio_service_tests PRIVATE stubs
    "${FIRMWARE_DIR}/services/radio_host"
    "${FIRMWARE_DIR}/services/radio_host/radio"
    "${FIRMWARE_DIR}/services/radio_host/usb"
    "${FIRMWARE_DIR}/common/include"
    "${FIRMWARE_DIR}/externals/radio-control-full/include"
    "${FIRMWARE_DIR}/externals/modem-core-full")
target_compile_options(radio_service_tests PRIVATE -Wall -Wextra -Wconversion -Werror -fno-exceptions -fno-rtti)
if(MINGW)
    target_link_options(radio_service_tests PRIVATE -static)
endif()
target_link_libraries(radio_service_tests PRIVATE osfw::runtime Catch2::Catch2WithMain)
catch_discover_tests(radio_service_tests TEST_PREFIX "radio-service: ")
