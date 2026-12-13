# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# modem-core-full (externals/modem-core-full): the modem's signal algorithms,
# shared with modem-terminal.
#
# Like os-frameworks and radio-control-full, its sources are compiled into
# the image with the image's CPU flags: modem-core-full builds host libraries
# only ("embedded cross-build is a consumer concern").  modem_core_attach()
# adds the sources an image uses: the M141 (2G ALE) transmit render (a frame
# encoded to tribit symbols and rendered to 48 kHz audio,
# modem/m141/modulation/ale_tx_render.hpp) and its receive path (48 kHz audio
# to described receptions, modem/m141/rx/reception_decoder.hpp).  Keep the
# lists in step with modem/CMakeLists.txt and modem/m141/CMakeLists.txt when
# the submodule moves.  Every image sees the headers (cmake/image.cmake).

# From this file, not from the project: the station's host tests
# (services/ale_station/tests) are a project of their own and use these lists.
set(MODEM_CORE_DIR "${CMAKE_CURRENT_LIST_DIR}/../externals/modem-core-full")

include_guard(GLOBAL)

if(NOT EXISTS "${MODEM_CORE_DIR}/modem/m141/rx/reception_decoder.hpp")
    message(FATAL_ERROR "externals/modem-core-full is missing or too old: run git submodule update --init")
endif()

set(MODEM_CORE_TX_SOURCES
    "${MODEM_CORE_DIR}/modem/common/status.cpp"
    "${MODEM_CORE_DIR}/modem/common/types.cpp"
    "${MODEM_CORE_DIR}/modem/m141/fec/golay.cpp"
    "${MODEM_CORE_DIR}/modem/m141/fec/word_coding.cpp"
    "${MODEM_CORE_DIR}/modem/m141/modulation/ale_tx_render.cpp"
    "${MODEM_CORE_DIR}/modem/m141/modulation/tone_synth.cpp"
    "${MODEM_CORE_DIR}/modem/m141/words/ale_frame.cpp")

set(MODEM_CORE_RX_SOURCES
    "${MODEM_CORE_DIR}/modem/m141/fec/golay_soft.cpp"
    "${MODEM_CORE_DIR}/modem/m141/orderwire/ale_orderwire.cpp"
    "${MODEM_CORE_DIR}/modem/m141/rx/frame_assembler.cpp"
    "${MODEM_CORE_DIR}/modem/m141/rx/receive_stream.cpp"
    "${MODEM_CORE_DIR}/modem/m141/rx/reception_decoder.cpp"
    "${MODEM_CORE_DIR}/modem/m141/rx/soft_word_decoder.cpp"
    "${MODEM_CORE_DIR}/modem/m141/rx/symbol_timing.cpp"
    "${MODEM_CORE_DIR}/modem/m141/rx/tone_background.cpp"
    "${MODEM_CORE_DIR}/modem/m141/rx/tone_detector.cpp"
    "${MODEM_CORE_DIR}/modem/m141/rx/tone_snr.cpp"
    "${MODEM_CORE_DIR}/modem/m141/rx/word_tracker.cpp")

# The link protocol (MIL-STD-188-141D A.5.5): the station's link state
# machine and what it builds and reads frames with.  The control role runs it
# on the M4 (services/ale_station/station_link.cpp).
set(MODEM_CORE_LINK_SOURCES
    "${MODEM_CORE_DIR}/modem/common/status.cpp"
    "${MODEM_CORE_DIR}/modem/common/types.cpp"
    "${MODEM_CORE_DIR}/modem/m141/aqc/aqc_frame.cpp"
    "${MODEM_CORE_DIR}/modem/m141/link/link_station.cpp"
    "${MODEM_CORE_DIR}/modem/m141/orderwire/ale_orderwire.cpp"
    "${MODEM_CORE_DIR}/modem/m141/rx/frame_assembler.cpp"
    "${MODEM_CORE_DIR}/modem/m141/words/ale_frame.cpp")

# modem_core_attach_link(image): the link protocol, at -Os (no arithmetic to
# match: it is a state machine; the M4's memory is what counts).
function(modem_core_attach_link image)
    target_sources(${image} PRIVATE ${MODEM_CORE_LINK_SOURCES})
    set_source_files_properties(${MODEM_CORE_LINK_SOURCES} TARGET_DIRECTORY ${image}
        PROPERTIES COMPILE_OPTIONS "-ffp-contract=off;-Os")
endfunction()

# modem_core_attach(image [sources...]): the transmit and receive sources,
# plus any of the image's own sources that do the modem's arithmetic, built
# as modem-core-full builds them.  -ffp-contract=off: no fused multiply-add,
# so a*b+c rounds the same on the A7 as on the PC (modem-core-full's own
# rule).  -O2 in every configuration: the receiver must keep up with live
# audio even in a debug image, and optimisation does not change IEEE results.
function(modem_core_attach image)
    set(sources ${MODEM_CORE_TX_SOURCES} ${MODEM_CORE_RX_SOURCES} ${ARGN})
    target_sources(${image} PRIVATE ${MODEM_CORE_TX_SOURCES} ${MODEM_CORE_RX_SOURCES})
    set_source_files_properties(${sources} TARGET_DIRECTORY ${image}
        PROPERTIES COMPILE_OPTIONS "-ffp-contract=off;-O2")
    target_include_directories(${image} PRIVATE "${MODEM_CORE_DIR}")
endfunction()
