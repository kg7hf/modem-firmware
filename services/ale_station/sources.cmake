# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# ALE station service: the ALE1 v1.0 endpoint modem-terminal's remote ALE
# station talks to over the PC link, and the station behind it (receive,
# scan and sounding).
# Portable C++: no chip headers, no allocation (link/pc_link.hpp for the
# byte stream).
#
# A role includes this file and adds ALE_STATION_SOURCES and
# ALE_STATION_INCLUDE_DIRS to its image (roles/control/role.cmake).

set(ALE_STATION_DIR "${CMAKE_CURRENT_LIST_DIR}")

set(ALE_STATION_SOURCES
    "${ALE_STATION_DIR}/ale1_wire.cpp"
    "${ALE_STATION_DIR}/endpoint.cpp"
    "${ALE_STATION_DIR}/endpoint_link.cpp"
    "${ALE_STATION_DIR}/endpoint_radio.cpp"
    "${ALE_STATION_DIR}/radio_store.cpp"
    "${ALE_STATION_DIR}/reception_store.cpp"
    "${ALE_STATION_DIR}/render_client.cpp"
    "${ALE_STATION_DIR}/settings.cpp"
    "${ALE_STATION_DIR}/settings_store.cpp"
    "${ALE_STATION_DIR}/station.cpp"
    "${ALE_STATION_DIR}/station_link.cpp")

set(ALE_STATION_INCLUDE_DIRS "${ALE_STATION_DIR}")
