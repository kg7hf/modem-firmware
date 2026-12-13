/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Memory shared by the i.MX RT1176's Cortex-M7 and Cortex-M4 images.
 *
 * Both cores see the OCRAM at the same address, and so does the USB
 * controllers' DMA. The M7 maps all of it non-cacheable (cm7/mpu_cm7.c) and
 * the M4 runs with its caches off, so the only ordering needed between the
 * cores is a memory barrier between writing data and publishing an index.
 *
 *   memory                 M4 address    M7 address    use
 *   M4 ITCM       128 KB   0x1FFE0000    0x20200000    M4 vectors, time-critical code
 *   M4 DTCM       128 KB   0x20000000    0x20220000    M4 data, bss, heap, stacks
 *   OCRAM1        512 KB   0x20240000    (same)        below
 *   OCRAM2        512 KB   0x202C0000    (same)        the rest of the M4's code and
 *                                                      .data's load image
 *
 * OCRAM1:
 *   0x20240000  64 KB  shared between the cores, laid out as the DK1's
 *                      SRAM3: the boot hand-off and M4 log at its start
 *                      (m4_handoff.h), then the transmit render mailbox
 *                      (mmTX_RENDER_OFFSET, common/include/link/tx_render.h),
 *                      the receive path's counters and reception slots
 *                      (mmRX_SHARED_OFFSET), the frame the link station wants
 *                      rendered (mmTX_FRAME_OFFSET) and, in the upper 32 KB,
 *                      the receive audio ring (mmRX_AUDIO_OFFSET).
 *   0x20250000  64 KB  the M4's USB DMA area (.usb_dma): TinyUSB's device
 *                      and host buffers and the EHCI schedule. The USB
 *                      controllers cannot reach the M4's TCM.
 *   0x20260000 384 KB  the M4's large buffers (.bss.large.*, and the USB audio
 *                      receive ring, .bss.uac_rx_ring)
 *
 * The M7 sets the M4's clock before it copies the image into the M4's TCM.
 *
 * Plain C, no core-specific code: this file is included by both images.
 */

#ifndef MEMORY_MAP_H
#define MEMORY_MAP_H

#define mmM4_ITCM_M4             0x1FFE0000UL
#define mmM4_ITCM_M7             0x20200000UL
#define mmM4_ITCM_SIZE           0x00020000UL
#define mmM4_DTCM_M7             0x20220000UL

#define mmOCRAM1_BASE            0x20240000UL
#define mmOCRAM2_BASE            0x202C0000UL
#define mmOCRAM2_SIZE            0x00080000UL

#define mmSHARED_BASE            mmOCRAM1_BASE
#define mmSHARED_SIZE            0x00010000UL
#define mmSHARED_M4              mmSHARED_BASE
#define mmSHARED_M7              mmSHARED_BASE

#define mmUSB_DMA_BASE           0x20250000UL
#define mmUSB_DMA_SIZE           0x00010000UL
#define mmM4_LARGE_BASE          0x20260000UL
#define mmM4_LARGE_SIZE          0x00060000UL

/* Within the shared area, as on the DK1 (platform/stm32mp15/include/memory_map.h). */
#define mmTX_RENDER_OFFSET       0x00004100UL
#define mmRX_SHARED_OFFSET       0x00004200UL
#define mmTX_FRAME_OFFSET        0x00007400UL
#define mmTX_FRAME_SIZE          0x00000400UL
#define mmRX_AUDIO_OFFSET        0x00008000UL
#define mmRX_AUDIO_SIZE          0x00008000UL

#endif /* MEMORY_MAP_H */
