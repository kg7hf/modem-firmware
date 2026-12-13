# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Role "control": the station's control plane and its PC link end, the ALE1
# station endpoint (services/ale_station), run by one supervised service
# (control.cpp).
#
# role_control_attach(image) adds the role to an image (cmake/image.cmake).
# The role is compiled inside each image that holds it, with that image's
# FreeRTOS configuration and CPU flags.

set(ROLE_CONTROL_DIR "${CMAKE_CURRENT_LIST_DIR}")

include(${PROJECT_SOURCE_DIR}/services/ale_station/sources.cmake)
include("${PROJECT_SOURCE_DIR}/cmake/modem_core.cmake")

function(role_control_attach image)
    target_sources(${image} PRIVATE ${ROLE_CONTROL_DIR}/control.cpp ${ALE_STATION_SOURCES})
    target_include_directories(${image} PRIVATE ${ROLE_CONTROL_DIR} ${ALE_STATION_INCLUDE_DIRS})
    modem_core_attach_link(${image}) # the station's calls
endfunction()
