/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Starting the Cortex-M4 from A7 core 0, and the shared hardware set-up the
 * M4 relies on.
 *
 * The A7 is the boot master: it sets up the clock tree, the PMIC and the
 * USB PHY, opens the memories and peripherals the M4 uses in the ETZPC
 * (the M4 is a non-secure bus master; without TF-A nothing else does
 * this), copies the M4 image into RETRAM and releases the M4.
 */

#ifndef M4_CONTROL_H
#define M4_CONTROL_H

#include <stdint.h>

#define m4ERR_ETZPC_LOCKED     ( -1 )
#define m4ERR_COPY             ( -2 )
#define m4ERR_NO_START         ( -3 )
#define m4ERR_USB_SUPPLY       ( -4 )
#define m4ERR_USB_REGULATOR    ( -5 )
#define m4ERR_FAULT            ( -6 )   /* the M4 started, then faulted */

/* Stop an M4 and USB controllers left running by an earlier image (for
 * example across a debugger reload of the A7).  Call before
 * SystemClock_Config(): reprogramming the PLLs while the old M4 or the
 * EHCI's DMA is using the MCU and AXI buses wedged the A7. */
void vM4StopAndQuiesceUSB( void );

/* Power and clock the USB PHY, lock its PLL and route PHY port 2 to the
 * OTG controller, so the M4 can run the OTG as a device on CN7.  Also
 * clocks and resets the USB host controller (EHCI/OHCI, PHY port 1 to the
 * on-board hub and the USB-A ports), which the M4 runs as the radio's host.
 * Prints what it found and did.  Returns 0 or an m4ERR_ value. */
int32_t lUSBPhyPrepareForOTG( void );

/* Hold and reset the M4, copy the image (its RETRAM part and its SRAM2
 * part: platform/stm32mp15/cm4/STM32MP157DXX_CM4.ld), fill the hand-off
 * block, and release the M4.  Waits up to 200 ms for the M4 to reach
 * main(), sleeping between checks when called from a task (main.c calls it
 * from the "m4" task, once the scheduler runs).  Returns 0 or an m4ERR_
 * value; m4ERR_FAULT if the M4 faulted while starting. */
int32_t lM4Start( const uint8_t * pucImage,
                  uint32_t ulLength,
                  const uint8_t * pucSram2Image,
                  uint32_t ulSram2Length,
                  uint32_t ulUSBPhyReady );

/* Copy any new M4 log text to the console and report an M4 fault once.
 * Call periodically (hal::cores::poll(), from the control role's task). */
void vM4LogPump( void );

#endif /* M4_CONTROL_H */
