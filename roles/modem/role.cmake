# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Role "modem": the modem encoder/decoder, on modem-core-full
# (cmake/modem_core.cmake).  For now the transmit render, checked at
# start-up (tx_selftest.hpp).
#
# role_modem_attach(image) adds the role to an image (cmake/image.cmake).

set(ROLE_MODEM_DIR "${CMAKE_CURRENT_LIST_DIR}")

include("${PROJECT_SOURCE_DIR}/cmake/modem_core.cmake")

function(role_modem_attach image)
    target_sources(${image} PRIVATE
        ${ROLE_MODEM_DIR}/modem.cpp
        ${ROLE_MODEM_DIR}/tx_selftest.cpp)
    target_include_directories(${image} PRIVATE ${ROLE_MODEM_DIR})
    modem_core_attach(${image} ${ROLE_MODEM_DIR}/tx_selftest.cpp)
endfunction()
