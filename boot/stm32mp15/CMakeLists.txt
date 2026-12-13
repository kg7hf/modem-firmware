# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Boot for the STM32MP15 (two-stage SD card boot, no TF-A or U-Boot).
#
#   ca7_fsbl                stage 1: in SYSRAM, brings up the DDR and loads stage 2
#   ca7_core0_ddr.stage2    stage 2: the board's A7 core 0 image linked for DDR
#                           (ca7_core0_ddr), behind the header stage 1 checks
#   cm4.m4img               the M4 image, behind the header stage 1 and core 0 check
#   ca7_boot_sdcard         16 MiB card image: stage 1 in fsbl1/fsbl2, stage 2 in
#                           ssbl, the M4 image in m4
#   sdcard_writer_ddr       writes all three to the card in the DK1's slot
#
# ca7_core0_ddr is declared by the board (board/<board>/CMakeLists.txt).

set(BOOT_TOOLS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tools")
set(SDCARD_WRITER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/sdcard_writer")

#-----------------------------------------------------------
# Stage 1, the first-stage boot loader (fsbl/): in SYSRAM, loaded by the
# boot ROM.  It brings up the DDR3L (ddr_stm32mp1.c), loads stage 2 from the
# card's ssbl partition into DDR and jumps to it.  Its update mode
# (fsbl_update.c, boot/stm32mp15/tools/fsbl_update.py) rewrites ssbl over the console UART.
#-----------------------------------------------------------
add_executable(ca7_fsbl
    ${CA7_PLATFORM_SOURCES}
    ${PLATFORM_DIR}/ca7/src/ddr_stm32mp1.c
    ${PLATFORM_DIR}/ca7/src/sd_host_sdmmc.c
    ${PROJECT_SOURCE_DIR}/common/src/sd_card.c
    fsbl/fsbl_main.c
    fsbl/fsbl_update.c)

ca7_image_settings(ca7_fsbl ${CA7_SYSRAM_LINKER_SCRIPT})
target_link_libraries(ca7_fsbl PRIVATE cmsis_ca7 hal_api)   # hal_api: storage/sd_card.h

add_custom_command(TARGET ca7_fsbl POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:ca7_fsbl> $<TARGET_FILE_DIR:ca7_fsbl>/ca7_fsbl.bin
    COMMAND ${CMAKE_SIZE} $<TARGET_FILE:ca7_fsbl>
    VERBATIM)

if(Python3_Interpreter_FOUND)
    set(STAGE2_IMAGE ${CMAKE_BINARY_DIR}/ca7_core0_ddr.stage2)

    add_custom_command(TARGET ca7_fsbl POST_BUILD
        COMMAND ${Python3_EXECUTABLE} ${BOOT_TOOLS_DIR}/stm32_fsbl_header.py
            $<TARGET_FILE_DIR:ca7_fsbl>/ca7_fsbl.bin
            $<TARGET_FILE_DIR:ca7_fsbl>/ca7_fsbl.stm32
            --elf $<TARGET_FILE:ca7_fsbl>
        VERBATIM)

    # Stage 2: the core 0 image linked for DDR behind the header stage 1
    # checks (tools/make_stage2.py, fsbl/stage2_image.h).
    add_custom_command(OUTPUT ${STAGE2_IMAGE}
        COMMAND ${Python3_EXECUTABLE} ${BOOT_TOOLS_DIR}/make_stage2.py
            ${CMAKE_BINARY_DIR}/ca7_core0_ddr.bin ${STAGE2_IMAGE}
            --elf $<TARGET_FILE:ca7_core0_ddr>
        DEPENDS ca7_core0_ddr ${BOOT_TOOLS_DIR}/make_stage2.py
        COMMENT "Stage 2 image (ca7_core0_ddr.stage2)"
        VERBATIM)

    # The M4 image for the card's m4 partition: the cm4 image's two load
    # images behind the header stage 1 and core 0 check
    # (tools/make_m4_image.py, platform/stm32mp15/include/m4_image.h).  A
    # debug session puts it in the DDR with gdb (.vscode/launch.json).
    set(M4_IMAGE ${CMAKE_BINARY_DIR}/cm4.m4img)
    add_custom_command(OUTPUT ${M4_IMAGE}
        COMMAND ${Python3_EXECUTABLE} ${BOOT_TOOLS_DIR}/make_m4_image.py
            ${CMAKE_BINARY_DIR}/cm4.bin ${CMAKE_BINARY_DIR}/cm4_sram2.bin ${M4_IMAGE}
        DEPENDS cm4 ${BOOT_TOOLS_DIR}/make_m4_image.py
        COMMENT "M4 image (cm4.m4img)"
        VERBATIM)

    add_custom_target(ca7_core0_boot_images ALL DEPENDS ${STAGE2_IMAGE} ${M4_IMAGE})

    # Two-stage boot: stage 1 (ca7_fsbl.stm32) in fsbl1/fsbl2, stage 2
    # (ca7_core0_ddr.stage2) in ssbl, the M4 image (cm4.m4img) in m4.
    # ca7_boot_sdcard.img is a 16 MiB card image; tools/write_sdcard.ps1
    # writes a card from the build folder.
    add_custom_target(ca7_boot_sdcard ALL
        COMMAND ${Python3_EXECUTABLE} ${BOOT_TOOLS_DIR}/make_sdcard.py
            ${CMAKE_BINARY_DIR}/ca7_fsbl.stm32
            --ssbl ${STAGE2_IMAGE}
            --m4 ${M4_IMAGE}
            --image ${CMAKE_BINARY_DIR}/ca7_boot_sdcard.img
        DEPENDS ca7_fsbl ${STAGE2_IMAGE} ${M4_IMAGE}
        COMMENT "Two-stage SD card image (stage 1, stage 2, M4)"
        VERBATIM)
    add_dependencies(ca7_boot_sdcard ca7_fsbl ca7_core0_boot_images)

    #-------------------------------------------------------
    # SD card writer for the two-stage boot: linked for DDR (stage 1 brings
    # the DDR up and waits, then the debugger loads this), it writes stage 1
    # (ca7_fsbl.stm32) to fsbl1/fsbl2, stage 2 (ca7_core0_ddr.stage2) to
    # ssbl and the M4 image (cm4.m4img) to m4, all built in.  See README.md.
    #-------------------------------------------------------
    add_executable(sdcard_writer_ddr
        ${CA7_PLATFORM_SOURCES}
        ${PLATFORM_DIR}/ca7/src/sd_host_sdmmc.c
        ${PROJECT_SOURCE_DIR}/common/src/sd_card.c
        ${SDCARD_WRITER_DIR}/sdcard_writer.c
        ${SDCARD_WRITER_DIR}/boot_images.S)

    ca7_image_settings(sdcard_writer_ddr ${CA7_DDR_LINKER_SCRIPT})
    target_link_libraries(sdcard_writer_ddr PRIVATE cmsis_ca7 hal_api)
    target_compile_definitions(sdcard_writer_ddr PRIVATE boardDDR_IS_INITIALISED)
    target_include_directories(sdcard_writer_ddr PRIVATE fsbl)   # stage2_image.h

    add_dependencies(sdcard_writer_ddr ca7_fsbl ca7_core0_boot_images)
    set_source_files_properties(${SDCARD_WRITER_DIR}/boot_images.S PROPERTIES
        OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/ca7_fsbl.elf;${STAGE2_IMAGE};${M4_IMAGE}")
    target_compile_options(sdcard_writer_ddr PRIVATE
        $<$<COMPILE_LANGUAGE:ASM>:-Wa,-I${CMAKE_BINARY_DIR}>)
endif()
