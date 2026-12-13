/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Memory map shared by the Cortex-A7 and Cortex-M4 images.
 *
 * The M4 and the A7 see the MCU memories at different addresses:
 *
 *   memory           size    M4 address    A7 address (as mapped by our MMU)
 *   RETRAM            64 KB  0x00000000    0x38000000  (uncached)
 *   MCU SRAM1        128 KB  0x10000000    0x30000000  (uncached alias)
 *   MCU SRAM2        128 KB  0x10020000    0x30020000
 *   MCU SRAM3         64 KB  0x10040000    0x30040000
 *   MCU SRAM4         64 KB  0x10050000    0x30050000
 *
 * (Linux stm32mp151.dtsi, mlahb dma-ranges: M4 0x00000000 = 0x38000000,
 * M4 0x10000000 = 0x10000000, and 0x30000000 aliases the same SRAM.)
 *
 * The M4 can also reach MCU SRAM at 0x30000000, and other bus masters (the
 * USB host controller's DMA, for one) reach it ONLY there.  So the M4 links
 * its data at 0x30000000 (platform/stm32mp15/cm4/STM32MP157DXX_CM4.ld), and any buffer handed
 * to a DMA master must use that alias.
 *
 * Use:
 *   RETRAM      M4 vectors and time-critical code and read-only data (the
 *               kernel, the USB host transfer path, the audio).  The M4
 *               boots from 0.
 *   SRAM1       M4 data, bss, FreeRTOS heap and stacks (linked at 0x30000000).
 *   SRAM2       the rest of the M4's code and read-only data, and .data's
 *               load image (linked at 0x10020000); see
 *               cm4/STM32MP157DXX_CM4.ld.
 *   SRAM3       shared between the cores: boot hand-off and M4 log at its
 *               start; after them the transmit render mailbox
 *               (mmTX_RENDER_OFFSET, common/include/link/tx_render.h) and
 *               the receive path's counters and reception slots
 *               (mmRX_SHARED_OFFSET); then the frame the link station wants
 *               rendered (mmTX_FRAME_OFFSET, tx_render.h); the upper 32 KB
 *               the receive audio ring (mmRX_AUDIO_OFFSET,
 *               common/include/link/rx_shared.hpp).
 *   SRAM4       M4 large buffers (.bss.large.*: the PC link's frame buffer),
 *               linked at 0x30050000; the rest spare.
 *
 * Plain C, no core-specific code: this file is included by both images.
 */

#ifndef MEMORY_MAP_H
#define MEMORY_MAP_H

#define mmRETRAM_SIZE            0x00010000UL
#define mmRETRAM_M4              0x00000000UL
#define mmRETRAM_A7              0x38000000UL

#define mmSRAM1_M4               0x10000000UL
#define mmSRAM1_SIZE             0x00020000UL
#define mmSRAM2_M4               0x10020000UL
#define mmSRAM2_SIZE             0x00020000UL
#define mmSRAM3_M4               0x10040000UL
#define mmSRAM3_SIZE             0x00010000UL
#define mmSRAM4_M4               0x10050000UL
#define mmSRAM4_SIZE             0x00010000UL

/* The A7 reaches MCU SRAM through its uncached 0x30000000 alias. */
#define mmMCU_SRAM_A7_OFFSET     0x20000000UL
#define mmM4_TO_A7( m4_addr )    ( ( m4_addr ) + mmMCU_SRAM_A7_OFFSET )

/* USB host DMA area: the top 32 KB of SYSRAM.  The USB host controller
 * (EHCI) cannot reach the MCU SRAMs at either alias (it halted with a Host
 * System Error on its first schedule fetch), so the M4 keeps TinyUSB's host
 * DMA structures here.  The A7 image leaves this block out of its linker
 * region and makes it non-secure in the ETZPC (TZMA1), so the M4 and the
 * EHCI can use it.  Same address for every core and master. */
#define mmSYSRAM_BASE            0x2FFC0000UL
#define mmSYSRAM_SIZE            0x00040000UL
#define mmUSB_DMA_BASE           0x2FFF8000UL
#define mmUSB_DMA_SIZE           0x00008000UL

/* Shared area at the start of SRAM3. */
#define mmSHARED_M4              mmSRAM3_M4
#define mmSHARED_A7              mmM4_TO_A7( mmSHARED_M4 )
#define mmSHARED_SIZE            mmSRAM3_SIZE

/* After the hand-off block (0x4044): the transmit render mailbox, then the
 * receive path's counters and reception slots.  The upper 32 KB: the receive
 * audio ring (16384 samples, 341 ms). */
#define mmTX_RENDER_OFFSET       0x00004100UL
#define mmRX_SHARED_OFFSET       0x00004200UL
#define mmTX_FRAME_OFFSET        0x00007400UL
#define mmTX_FRAME_SIZE          0x00000400UL
#define mmRX_AUDIO_OFFSET        0x00008000UL
#define mmRX_AUDIO_SIZE          0x00008000UL

#endif /* MEMORY_MAP_H */
