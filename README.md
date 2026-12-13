<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# modem-firmware

Bare-metal FreeRTOS firmware for multi-core embedded parts, with no Linux,
TF-A, OP-TEE or U-Boot. Boards:

| Board | Platform | Images (core = roles) | State |
|---|---|---|---|
| STM32MP157D-DK1 | `stm32mp15` | M4 = io + control, A7 core 0 = modem (streaming decoder), A7 core 1 parked | runs, boots from SD |
| MIMXRT1170-EVK | `imxrt1170` | M7 = modem (boot core), M4 = io + control | M4 start, USB, storage and SDRAM support implemented; cross-build support, not a new hardware qualification |
| SK-AM64 (AM6442) | `am64x` | R5F 0-0 = modem (boot core; 2G ALE transmit render for now), M4F = io + control | runs from OSPI flash: the M4F hosts the DigiRig over its own xHCI driver (audio both ways, FT-817 CAT) and the PC link on MCU_UART0; receive, scan and transmit pass on the bench ([boot/am64x/README.md](boot/am64x/README.md)); decoders on the A53s to come |

The roles (`roles/`):

| Role | Job |
|---|---|
| io | all USB and the codec: USB host to the radio (audio and CI-V, radio control behind a radio abstraction), USB device to the PC, the onboard codec |
| control | the station's control plane and the PC link: the ALE1 endpoint modem-terminal's remote ALE station connects to (receive, scan, calls, soundings and controller-loss policy) |
| modem | the encoder/decoder on modem-core-full, the implemented 2G ALE streaming receiver and transmit renderer |

On the DK1:

Today A7 core 0 and the Cortex-M4 run, and every task on both is an
os-frameworks service under its core's watchdog. The M4 is audio and
control: it runs FreeRTOS and TinyUSB, with the USB host on the USB-A ports
for the radio (see [roles/io/README.md](roles/io/README.md)) and a CDC device
to the PC on CN7. That CDC port is the PC link: modem-terminal's remote ALE
station connects to the M4's ALE1 endpoint over it
([services/ale_station/README.md](services/ale_station/README.md)). Only
control and decoded data go to the PC, never audio. A7 core 0 starts the M4 and runs the streaming decoder and transmitter.
A7 core 1 remains parked; no second-A7 image is advertised. The A7 is
never the control point. The system boots on its
own from the SD card, or under the debugger.

The A7 board support started as the locally created
`CORTEX_A7_STM32MP157_DK_GCC` demo (MIT), then moved to this layout and
the CMSIS register definitions. It was not an upstream FreeRTOS release.
[Third-party origins](THIRD_PARTY.md) retains the actual attribution.

## Layout

The code is organised by role (the job an image does), not by core. A board
says which core runs which role: on the STM32MP157 the io and control roles
run on the M4 and the modem role on A7 core 0; a chip with other cores maps
them differently.

Roles and services reach the hardware only through `hal` (`common/include/hal`), a small C++
interface with no chip headers: console, LED, system start-up, the other
cores, USB controller set-up. Each platform (and board) implements it, and
an image links exactly one implementation. New code is C++23 (no
exceptions, no RTTI; `.clang-format` is the house style); C remains where
the code is third-party or not yet migrated.

A role is a library: its `start()` creates its tasks, and `role.cmake`
defines `role_<role>_attach(image)`. An image is one core's firmware: the
board declares it (`modem_image()` in `board/<board>/CMakeLists.txt`) with a
core, a linker script, a FreeRTOS configuration and the roles it holds. The
image gets the platform's code for that core, a kernel built with its
configuration, the common `main()` (`common/src/image_main.cpp`: start-up,
the watchdog and supervision, the roles, the scheduler) and its roles,
compiled for that core. A single-core chip can hold every role in one image.

```
roles/                one application per job (a library: start() creates its tasks)
  control/            control (the M4 here): control.cpp, the ALE1 station endpoint's service
  io/                 USB, radio and codec I/O (the M4 here): io.cpp, usb/ (TinyUSB device and
                      host, tusb_config.h); see its README
  modem/              the modem encoder/decoder (A7-0 on the DK1, the M7 on the RT1170): the 2G ALE
                      streaming receive and transmit render (see its README)
services/             portable code shared by the roles, with no chip headers
  radio_host/         the radio's USB: radio abstraction, the radio's CI-V (radio-control-full's
                      IcomCiv), radio service, UAC host, fixed EHCI driver
  ale_station/        the ALE1 endpoint and receive/scan/link station, tools/ale1_probe.py to exercise it from the PC
platform/stm32mp15/   chip support for the STM32MP15
  include/            memory_map.h (the chip's memory map) and m4_handoff.h (the A7-to-M4
                      hand-off block), used by the A7 and the M4
  ca7/                A7: startup, system, clocks, MMU, GIC, generic-timer tick, console UART,
                      console lock, SDMMC, DDR controller, M4 start and cm4.bin; linker scripts
                      (SYSRAM for stage 1, DDR for stage 2); hal_ca7.cpp, the hal on the boot core
  cm4/                M4: startup, system, log ring, TinyUSB chip ports and config, linker
                      script; hal_cm4.cpp and usb/usb_port.cpp, the hal on the M4
  platform.cmake      CMSIS targets, per-core sources, platform_image(), platform_freertos_kernel()
platform/imxrt1170/   chip support for the i.MX RT1176 (register-level, NXP device headers)
  include/chip.h      the device header for the core being built
  src/                start-up (vector table, reset) for both cores
  cm7/                M7: FlexSPI NOR boot header (FCB, IVT), system (watchdogs, I-cache, clock
                      read-back), LPUART1 console; hal_cm7.cpp; linker script (XIP flash, DTCM)
  cm4/                M4: system, hal_cm4.cpp, USB and SD host support; linker script (TCM)
  platform.cmake      the same functions as every platform
platform/am64x/      chip support for the TI AM64x
  r5f/                R5F 0-0: start-up, MPU, VIM, tick, RTI watchdog, TI-SCI (clocks, starting
                      the M4F), carrying and starting the M4F image; linker script
  m4f/                M4F: start-up, RAT, MCU_RTI0 watchdog, PC link on MCU_UART0, the USB0
                      xHCI host driver for TinyUSB (xhci, hcd_xhci, usb0_host); linker script
board/sk-am64/        the SK-AM64's images: r5f0_0 = modem (carries the M4F image), m4f = io and
                      control (the core map is in its CMakeLists.txt)
board/mimxrt1170-evk/
  CMakeLists.txt      the EVK's images: cm7 = modem, cm4 = io and control
  images/<image>/     each image's FreeRTOSConfig.h
  board.cmake, src/board.cpp   console pins, user LED (hal::led)
board/stm32mp157d-dk1/
  CMakeLists.txt      the DK1's images: cm4 = io and control, ca7_core0_ddr (stage 2) = modem
  images/<image>/     each image's FreeRTOSConfig.h
  board.cmake         board sources, the platform it is built on
  ...                 board.c/.h, LED, STPMIC1, DDR3L parameters; debug/ (OpenOCD
                      configuration, gdb memory maps)
common/               portable code and interfaces, no chip headers
  include/hal/        the interface roles program against: console, led, system, cores, time,
                      watchdog, usb, result (include root common/include: #include "hal/console.hpp")
  include/link/      bounded inter-core audio/render/reception interfaces
  src/image_main.cpp  every image's main(), its supervised image service, FreeRTOS hooks
  src/firmware_board  the os-frameworks Board on top of hal:: (time, watchdog, fault record)
  src/console_format  the printf subset for hal::console implementations
boot/stm32mp15/       the two-stage SD card boot
  fsbl/               stage 1 (ca7_fsbl): DDR3L bring-up and test, stage-2 loader, UART update
  sdcard_writer/      the on-board card writer (debugger-loaded) and its gdb scripts
  tools/              boot image and card tools, fsbl_update.py
boot/am64x/           TI's bootloader as stage 1 (see its README): selftest/ (r5f_selftest, the
                      bring-up self-test), tools/ (make_appimage.py, uart_load.py, flash_boot.py,
                      jtag_reset.py),
                      debug/ (OpenOCD for the XDS110)
third_party/          cmsis/ (Arm CMSIS-Core(A)/(M), ST STM32MP1 device headers);
                      nxp-device/ (NXP MIMXRT1176 device headers, pinned: see its README);
                      freertos-kernel/ (submodule, V11.3.3, ARM_CA9 and ARM_CM4F ports);
                      tinyusb/ (submodule, 0.21.0)
externals/os-frameworks/   the supervised task framework used by the roles (submodule, pinned);
                      compiled into each image for its core and kernel (cmake/osfw.cmake), with
                      FreeRTOS static allocation on in every image (dynamic stays on)
externals/radio-control-full/   radio control shared with modem-terminal (submodule, pinned): the
                      brand-neutral radio_control::Radio and its protocols (Icom CI-V); compiled
                      into the io role's image (services/radio_host/sources.cmake)
externals/modem-core-full/   the modem's signal algorithms, shared with modem-terminal (submodule,
                      pinned): M141 receive, transmit and link logic; compiled into the appropriate image
                      (cmake/modem_core.cmake)
cmake/                arm-none-eabi toolchain file, per-core CPU flags, image.cmake (modem_image),
                      osfw.cmake (osfw_attach), modem_core.cmake (modem_core_attach)
CMakeLists.txt, CMakePresets.json   one preset per board and build type (dk1-debug, dk1-release,
                      evk-debug, evk-release, sk-debug, sk-release)
.vscode/              Build task, debug launch, IntelliSense
```

Each running core has its own image and single-core FreeRTOS kernel.
Every image is written to
the build folder itself: `build/dk1-debug/ca7_core0_ddr.elf`, `cm4.elf`. A7 core 1 has no image in this release.

## How it runs

| Item | Implementation |
|---|---|
| Security state | Secure world, supervisor mode, as stage 1 hands over |
| Memory | Linked at 0xC0000000 in DDR, cached; stage 1 has brought the DDR up. The A7's encoder and decoder need the DDR, so there is no SYSRAM build of core 0 |
| Start-up | `Reset_Handler` disables and invalidates (does not clean) whatever caches and MMU the previous stage left on, then sets up stacks and the FPU and zeroes `.bss`; `SystemInit()` sets up the MMU; then `main()` |
| MMU | Flat identity map with 1 MB sections; address 0 is unmapped, so NULL dereferences fault |
| FreeRTOS port | `GCC_ARM_CA9` (ARMv7-A + GICv2), unchanged; `configUSE_TASK_FPU_SUPPORT = 2` |
| Tick | Cortex-A7 generic timer (STGEN, 24 MHz from the HSE), secure physical timer PPI 29, at `portLOWEST_USABLE_INTERRUPT_PRIORITY` |
| Interrupts | GIC-400, Group 0 as IRQ, 32 priority levels; dispatch through `vApplicationFPUSafeIRQHandler()` |
| Clocks | `SystemClock_Config()`: HSE 24 MHz (digital bypass); PLL1 800 MHz to the A7; AXI 266.5, APB4 133.25, APB5 66.6; MCU 208.9, APB1-3 104.4; PLL4 99 / 74.25 / 74.25 for kernel clocks. Same tree as TF-A on the DK boards, except the A7 runs at 800 MHz, not 650 |
| VDDCORE | Raised from 1.2 V to 1.35 V over I2C4 (STPMIC1 BUCK1, volatile register only; a power cycle restores 1.2 V) before PLL1 goes to 800 MHz. Parts not rated for 800 MHz, or a PMIC that does not answer, give 650 MHz |
| Console | UART4 (ST-LINK virtual COM port), 115200 8N1, polled, kernel clock on the HSI so it is unaffected by the clock switch |

Core 1 stays parked in the boot ROM. Core 0 starts the Cortex-M4 from an
image carried inside its own (`.incbin`), in two parts. `cm4.bin` holds the
vectors and the time-critical code and goes into RETRAM: the kernel, the USB
host transfer path and the radio's audio. `cm4_sram2.bin` holds the rest and
goes into MCU SRAM2: the PC link (USB device), the radio's CI-V control,
os-frameworks and the watchdog feeder, the log and start-up. A file goes to
SRAM2 unless the M4 linker script (`platform/stm32mp15/cm4/STM32MP157DXX_CM4.ld`)
lists it for RETRAM.

Start-up order on core 0:

1. **`main()`, before the scheduler:** board set-up and the console. Then the
   M4 is held in reset and both USB controllers are reset, so a reload
   never changes clocks under a running M4 or USB DMA. Then the clock
   switch, the board report, task creation and the scheduler. Nothing else
   happens before the scheduler.
2. **The image service, once FreeRTOS runs** (`hal::cores::start_secondaries()`):
   1. USB power and PHY: PMIC LDO4, the USB PHY's PLL, the STUSB1600;
   2. the ETZPC firewall opened for the M4 and its USB DMA area;
   3. the M4 image copied into RETRAM, and the hand-off block filled in;
   4. the M4 released, then a wait (sleeping, up to 200 ms) for it to
      report that it has started. A fault during start-up is a failure.
   After that the same task relays the M4's log to the console for good.

### Supervision and watchdogs

Every image arms its core's hardware watchdog in `main()` and runs its own
duty as an os-frameworks service (`AsyncTask`) under a `BasicWatchdog`
supervisor. The duty is starting the other cores and relaying their logs on
the boot core, and the heartbeat on a secondary core. A feeder task at the
top priority feeds the hardware watchdog only while the service stays
healthy: it reports within 300 ms, it started within 2 s, and the image
reached the scheduler within 5 s of `main()`. Otherwise the core resets. The
roles' own tasks are not supervised yet. The boot core prints why the chip
last reset (`Reset   power-on`, `watchdog`, and so on); the flags are read
and cleared once.

| Core | Watchdog | Timeout | Time base |
|------|----------|---------|-----------|
| DK1 A7 | IWDG1 (LSI) | 2 s | the A7 generic timer (STGEN, 24 MHz) |
| DK1 M4 | WWDG1 (MCU APB1) | about 320 ms | STGEN through its read-only view |
| EVK M7 | WDOG1 | 1 s | GPT1 at 1 MHz |
| EVK M4 | WDOG2 (not started yet) | 1 s | GPT1 |
| SK R5FSS0-0 | RTI8, through ESM0 to a warm reset | 1 s | the GTC (225 MHz) |
| SK M4F | MCU_RTI0, through MCU_ESM0 to a warm reset | 1 s | the GTC, through the RAT |

A debug halt freezes the core's watchdog in every build (DBGMCU on the DK1,
WDBG on the EVK, the RTI's RTIGCTRL.COS on the SK), so a breakpoint never resets the chip. A watchdog cannot
be stopped once started, so the DK1 debug scripts and the A7 gate the M4's
WWDG1 clock while the M4 is held or reloaded. The SD-card writers feed IWDG1,
because they are loaded over a running image.

The top 32 KB of SYSRAM (0x2FFF8000) is not part of the A7 image: it is the
M4's USB DMA area. The USB host controller cannot reach MCU SRAM.

## Requirements

* STM32CubeIDE 2.2.0 installed in `C:/ST`. It provides arm-none-eabi GCC
  14.3, GDB and ST's OpenOCD.
* CMake 3.22 or later and Ninja. The copies installed by the STM32Cube VS
  Code extension bundles (`%LOCALAPPDATA%/stm32cube/bundles`) work.
* VS Code with the Microsoft C/C++ extension (`ms-vscode.cpptools`).

Tool locations for VS Code are set in `.vscode/settings.json`. On the command
line, the toolchain file finds the compiler through `ARM_GCC_DIR`, the PATH,
or the STM32CubeIDE install.

## Getting the source and public dependencies

Use the [public build and test guide](docs/public/build-and-test.md) for a
prepared public source package. It requires explicit public core, radio
and framework trees, fetches only pinned public vendor sources, and never
falls back to private repositories. The retained `*-full` dependency
folder names are internal CMake layout names, not required repository URLs.

Private development checkouts can still use their existing Git submodules.
The public export deliberately excludes that private `.gitmodules` file.

## Building

From VS Code: **Terminal > Run Build Task** (Ctrl+Shift+B). From a shell with
CMake and Ninja on the PATH:

```
cmake --preset dk1-debug
cmake --build --preset dk1-debug
```

Each board has a Debug and a Release preset (`dk1-debug`, `dk1-release`);
the preset sets `BOARD`. The core 0 image is `build/dk1-debug/ca7_core0_ddr.elf`.
Release builds with `-O2`.

## Preparing the board

1. Put a card with stage 1 on it in the DK1's slot (see "Booting from the SD
   card" below; the first time, write it on engineering boot).
2. Set boot switch SW1 to **SD boot**: BOOT0 = ON, BOOT2 = ON. It stays
   there for debugging too.
3. Connect the USB-C power cable (the ST-LINK USB does not power the board)
   and the ST-LINK micro-USB cable.

Stage 1 brings up the DDR that core 0 runs from, so every session starts
with it. With the switches at SD boot and no card present, the ROM's
fallback loop runs the A7 non-secure with secure debug closed. The firmware
then faults when it enables the FPU. A card with Linux on it boots Linux.

## Running and debugging

In VS Code, choose **A7: build, load to DDR and debug** and press F5. Close
any terminal on CONSOLE_PORT first. VS Code builds, then:

1. holds stage 1 (`board/stm32mp157d-dk1/debug/hold_stage1.ps1`): it pulses
   NRST through the ST-LINK while `fsbl_update.py --hold` calls stage 1 on
   CONSOLE_PORT, so stage 1 stops with the DDR up and nothing else running (no
   stage 2, no M4, no watchdog);
2. starts OpenOCD, halts the A7, then flushes and disables its caches and
   MMU (`monitor a7_prepare_load`);
3. loads `ca7_core0_ddr.elf` into the DDR;
4. runs to `main()`.

Each session resets the board this way; the card is not written. Open CONSOLE_PORT
(the ST-LINK virtual COM port) at 115200 to see the console.
`.vscode/settings.json` names the console port and the Python
(`modemA7.consolePort`, `modemA7.python`; pyserial needed).

Expected output:

```
FreeRTOS on STM32MP157 Cortex-A7
  MIDR    0x410fc075   MPIDR 0x80000000 (core 0)
  SCTLR   0x00c5187d   ACTLR 0x00006040
  World   secure
  Part    RPN 0x81 (800 MHz rated)   PMIC 0x20   VDDCORE 1350 mV
  Clocks in MHz:
  MPU    800.00  (measured 800)
  AXI    266.50  APB4   133.25  APB5    66.62
  MCU    208.87  APB1   104.43  APB2   104.43  APB3   104.43
  PLL1   P      800.00  Q      400.00  R      400.00
  PLL2   P      266.50  Q      533.00  R      533.00
  PLL3   P      208.87  Q       24.57  R       11.29
  PLL4   P       99.00  Q       74.25  R       74.25
  CNTFRQ  24000000 Hz (STGEN on HSE)   UART4, I2C4 on HSI 64000000 Hz
  GIC     32 priority levels, 288 interrupt lines
  Image   0xc0000000 - 0xc0017270
  Reset   power-on
Starting the scheduler (watchdog 2000 ms)
  USB     PMIC LDO4 was 0x01, now on
  USB     PHY PLL 0xd400003c, MISC 0x00000000, PWR_CR3 0xf5000000, USBCKSELR 0x00000010
  CN7     STUSB1600 regs 0x0B-0x12: 00 f3 00 41 00 0a 02 00
  ETZPC   SYSRAM secure size 0x040 -> 0x038 pages (top 32 KB non-secure for USB DMA)
  M4      image 29908 bytes in RETRAM, 71580 in SRAM2, start ok (0)
[M4] M4 FreeRTOS on Cortex-M4, 208877929 Hz, image ...
[M4] Starting the scheduler (watchdog 321 ms)
[M4] USB: device stack running
[M4] USBH: host stack running
[M4] radio: service running, waiting for a radio
[M4] control: ALE station endpoint on the PC link
...
[M4] alive, tick 5050
```

Everything after "Starting the scheduler" comes from os-frameworks services
under each core's watchdog. Core 0's image service brings up USB power and
the M4, and relays the M4's `[M4]` lines. With a radio connected, the M4 then reports its
serial port, the start-up unkey and the audio streams.

## Booting from the SD card (no debugger)

The board runs the firmware by itself from a microSD card, in two stages and
without TF-A or U-Boot. The STM32MP15 boot ROM loads stage 1 from the card
into SYSRAM, and stage 1 loads the M4 image and core 0's image into the DDR.

### Two-stage boot: stage 1 in SYSRAM, core 0 in DDR

The ROM loads stage 1 (`ca7_fsbl.stm32`: the `.bin` behind the 256-byte
STM32 header the ROM expects, `boot/stm32mp15/tools/stm32_fsbl_header.py`) from
`fsbl1`/`fsbl2`. Stage 1 brings up the DDR, tests it (buses + 1 MB, about
110 ms), and reads stage 2 from the `ssbl` partition (LBA 1058-17441, 8 MiB).
Stage 2 is `ca7_core0_ddr`, which is core 0 linked to run cached from DDR at
0xC0000000. Stage 2 has a 32-byte `MFS2` header (`boot/stm32mp15/fsbl/stage2_image.h`)
with its load address, entry point, size and CRC32. Stage 1 checks the
header, copies the image into DDR, checks the CRC and jumps to the entry.
Stage 2 keeps the clocks and DDR as stage 1 left them. If `ssbl` is empty or
fails its checks, stage 1 prints why, blinks the LED evenly at 1 Hz and
waits, with the DDR up, for an update over the UART or a debugger. A steady
LED means the DDR failed.

The M4 image has a partition of its own, `m4` (LBA 19490-21537, 1 MiB), so
stage 2 does not carry it and each can be updated alone. It is `cm4.m4img`:
a 32-byte `MFM4` header (`platform/stm32mp15/include/m4_image.h`) with the
sizes of its two parts and a CRC32, then the RETRAM part (`cm4.bin`) and the
SRAM2 part (`cm4_sram2.bin`). Before stage 2, stage 1 copies the partition,
header included, to the top 1 MiB of the DDR (0xDFF00000, left out of stage
2's link region) and checks it. Core 0 checks it again, copies the two parts
into RETRAM and SRAM2 and starts the M4. Without a good M4 image the boot
goes on: stage 1 says why, and core 0 reports "M4 no image in the DDR" and
leaves the M4 stopped.

The build makes `ca7_fsbl.stm32`, `ca7_core0_ddr.stage2`
(`boot/stm32mp15/tools/make_stage2.py`), `cm4.m4img`
(`boot/stm32mp15/tools/make_m4_image.py`), the card image
`ca7_boot_sdcard.img`, and `sdcard_writer_ddr.elf`.

### Writing the card on the DK1 itself (no card reader)

`sdcard_writer_ddr.elf` (`boot/stm32mp15/sdcard_writer/`) is a small program
the debugger loads into the A7, with stage 1, stage 2 and the M4 image built
in. It uses
SDMMC1 (`platform/stm32mp15/ca7/src/sd_host_sdmmc.c` under `common/src/sd_card.c`) to write the card in
the DK1's own slot. It runs from DDR, so stage 1 has to bring the DDR up
first; this also works for a blank card. From this folder, with the card in
the DK1's slot, the board on engineering boot (BOOT0 = OFF, BOOT2 = ON), and
VS Code not holding the ST-LINK:

1. Load and run stage 1 under the debugger (`build/dk1-debug/ca7_fsbl.elf`,
   entry 0x2FFC2540). Wait for "DDR up" on the console.
2. Dry run (writes nothing):
   `arm-none-eabi-gdb -q -batch -x boot/stm32mp15/sdcard_writer/dry_run_ddr.gdb`
3. Write (**erases the card's partition table**):
   `arm-none-eabi-gdb -q -batch -x boot/stm32mp15/sdcard_writer/write_ddr.gdb`.
   It ends with "Done: 516 blocks written, 484 read back and verified."
4. Set SD boot (BOOT0 = ON, BOOT2 = ON) and reset. The console shows stage 1,
   then "M4 ... CRC ... ok", "Stage 2 ... CRC ... ok", "jump to 0xc0000040",
   and the core 0 banner with "Image 0xc0000000 - ...".

On a board that already boots from its card, step 1 needs no boot-switch
change: hold stage 1 in its update mode instead, with the DDR up and nothing
else running, then go on with step 2:

    python boot/stm32mp15/tools/fsbl_update.py CONSOLE_PORT --hold

and press reset. Don't load the writer over a running stage 2: that image's
watchdog and interrupts are live, and the chip resets once the writer runs.

Both scripts need OpenOCD running. As with any load, retry if the console
still shows the old program.

The writer only writes when `ulWriterArm` holds the value for "WRIT". The
write script sets it from gdb between `load` and run. A normal load always
leaves it clear, so a stray load of the writer is only ever a dry run. It
writes the MBR and primary GPT header last, so if it stops partway the card
never looks like a valid boot card.

### Updating stage 2 or the M4 without the debugger

Once the card holds stage 1, a new stage 2 or M4 image goes over the console
UART (the ST-LINK virtual COM port). It needs no debugger and no boot switch
change. Close any terminal on the port, run one of these, and press the
board's reset button:

    python boot/stm32mp15/tools/fsbl_update.py CONSOLE_PORT build/dk1-debug/ca7_core0_ddr.stage2
    python boot/stm32mp15/tools/fsbl_update.py CONSOLE_PORT build/dk1-debug/cm4.m4img

Every boot, stage 1 listens for 50 ms after the DDR test. When it also has no
good stage 2, it keeps listening. The script calls it, sends the image in
CRC-checked 512-byte blocks (about 9 s at 115200), and shows the report and
the board starting with it. The image's header says which partition it is
for. Stage 1 writes the card only once the whole image has arrived and its
CRC matches. It writes only that partition (`ssbl` or `m4`) and reads each
block back. A broken transfer leaves the card as it was. The protocol is in
`boot/stm32mp15/fsbl/fsbl_update.c`. Stage 1 itself (`fsbl1`/`fsbl2`) is still written
with the debugger, as above.

### Writing the card from the PC (card reader)

To write a card this way (this **erases the whole card**; use a spare card,
not the Linux one):

1. Put the card in a card reader and list the disks. This writes nothing:
   `.\boot\stm32mp15\tools\write_sdcard.ps1`
2. Find the card by its size and name. If in doubt, list again with the card
   out. Other USB disks, such as an RT1170 SD loader, look just like a card
   reader.
3. From an **Administrator** PowerShell in this folder:
   `.\boot\stm32mp15\tools\write_sdcard.ps1 -DiskNumber <n>`. It writes stage 1,
   stage 2 and the M4 image from `build\dk1-debug`. The script refuses system disks and
   debug-probe drives, asks you to type the number again, and reads `fsbl1`
   back to check it.
4. Windows may then say the card needs formatting. Don't format it.

Any disk imaging tool can write `ca7_boot_sdcard.img` instead. The
only drawback is that the backup GPT then sits at 16 MiB rather than at the
end of the card. The ROM reads the primary GPT, so it still boots.

On the board, set SW1 to SD boot (BOOT0 = ON, BOOT2 = ON), insert the card
and power-cycle. The console prints stage 1's report, then core 0's. While
core 0 runs, the blue LED flashes for 100 ms once a second (its image
service, `common/src/image_main.cpp`, so a stuck scheduler or service stops
it). Debugging needs no switch change ("Running and debugging"
above). To look at the image the card booted without reloading it, attach
with **A7: attach to running image**.

## Things worth knowing

* **Reloading over a running image.** Before loading, `a7_prepare_load`
  flushes and disables the caches. Without that, stale cache lines from the
  old image can be written back over the new code. `vGICInit()` also clears
  interrupts the old image left active, which would otherwise silently block
  the tick.
* **Interrupt priorities.** The lowest GIC priority level can never be
  delivered. Use `portLOWEST_USABLE_INTERRUPT_PRIORITY` or higher.
  Interrupts that call FreeRTOS `FromISR` functions need a priority value of
  `configMAX_API_CALL_INTERRUPT_PRIORITY` (18) or more.
* **Fault reports.** Undefined instruction, prefetch abort and data abort
  print the faulting address on the console and stop for the debugger.
* **Console output** sent while no program has CONSOLE_PORT open is buffered and
  appears all at once when the port is next opened.
* **"MPU (measured N)"** comes from the PMU cycle counter, timed against the
  generic timer. It checks the PLL, not just the register settings.
* **Keep gdb off unmapped addresses.** A gdb read of an address the MMU
  leaves unmapped, address 0 included, takes a data abort in the A7's debug
  logic. OpenOCD then cannot halt the core ("timeout waiting for DSCR bit
  change") until the board is power-cycled. Both launch configurations source
  `board/stm32mp157d-dk1/debug/a7_memory_map.gdb`, which lists the mapped ranges and makes gdb
  refuse everything else ("Cannot access memory"). Add any range you map in
  `mmu_stm32mp1xx.c` to that file, and source it in any gdb session of your
  own.

* **A load sometimes does not take.** About every other `load` from gdb
  leaves the *old* program running (the console keeps counting from before).
  The cause is not known. Loading again works; the scripts read the PC back
  and the console banner shows the new image's build time. An earlier
  version of this, the L2 cache writing the old image's dirty lines over the
  new one, is fixed: `Reset_Handler` now only invalidates the caches.
* **A wedged A7 (DSCR timeout) recovers without a power cycle:** pulse NRST
  through the ST-LINK (OpenOCD `adapter assert srst`, then `deassert`).
* **The M4 is stopped before the clocks change.** `main()` holds the M4 in
  reset and resets both USB controllers before `SystemClock_Config()`, and
  `a7_prepare_load` does the same, so a reload never changes clocks under a
  running M4 or a USB controller doing DMA.
* **Core 0 runs from the DDR only.** A SYSRAM build of it used to be the
  debug image, but it carried the M4 image too and filled SYSRAM (97%), and
  the encoder and decoder need far more. SYSRAM now holds only stage 1 (and
  the M4's USB DMA area at its top).
* **Both cores report their memory and load.** 30 s after start, then every
  10 minutes, each prints `memory:` lines (`[M4] memory:` from the M4): the
  heap free now and at its lowest, and the stack each task has never used.
  All tasks have static stacks, so the M4's heap is 4 KB (184 bytes used,
  measured with the station scanning and the PC link reconnecting) and core
  0's 2 KB (104 used). Size a new task's stack from these lines. Every 30 s
  each prints a `load:` line: the share of the 30 s no task but idle ran,
  and the three busiest tasks' shares, from FreeRTOS run-time stats counted
  in microseconds (`common/src/image_main.cpp`). An interrupt's time is
  counted to the task it interrupted, so an interrupt that wakes the core
  from idle counts as idle. Measured with the station scanning: core 0 31%
  busy, 30% of it in `tx render` (the receive decoder's loop), which matches
  the decoder's own `modem: receiver:` figure; the M4 3%.
  SRAM1 is 39% used, SRAM4 (the PC link's buffers, the settings copies, the
  event ring) 97%, SRAM2 (code) 55%, RETRAM 47%, the USB DMA area 83%.
* **The DDR3L works (stage 1, `ca7_fsbl`).** `platform/stm32mp15/ca7/src/ddr_stm32mp1.c`
  is ST's bring-up sequence, used under BSD-3-Clause, with the DK1's values
  in `ddr3l_dk1.h`. It does the following:
  * powers the DDR: BUCK2 at 1.35 V, VREF_DDR, LDO3 for termination;
  * brings up the controller and PHY, and runs DQS gate training;
  * opens the DDR in the TZC-400 and maps it uncached.

  On the DK1 the bring-up takes about 770 µs. A full 512 MB memory test
  (data bus, address bus, every word twice) passes in 57 s, uncached, run
  under the debugger. Stage 1 then loads stage 2 (core 0, in DDR) from the
  card (100 KB in 140 ms at 16 MHz): see "Two-stage boot" above.

## MIMXRT1170-EVK

```
cmake --preset evk-debug
cmake --build --preset evk-debug
```

The M7 boots from the EVK's 16 MB QSPI NOR flash and executes in place.
`build/evk-debug/cm7.bin` (and `.hex`) is the flash contents from
0x30000000: the boot header the ROM reads (FlexSPI configuration block at
0x400, image vector table at 0x1000), then the image from 0x2000. The
console is LPUART1, the EVK debug probe's USB serial port, at 115200 8N1.
`cm4.elf` is linked for the M4's TCM, where the M7 copies it.

Program the flash with NXP LinkServer through the EVK's debug probe (the
probe's drag-and-drop does not work on this board: it reports that it failed
to initialise the target):

```
LinkServer probes
LinkServer flash --probe <probe serial> MIMXRT1176:MIMXRT1170-EVK load build/evk-debug/cm7.elf
LinkServer probe <probe serial> wiretimedreset 100
```

The last line resets the board. An earlier bring-up image produced the
following banner; it predates M4 start and modem integration and is not the
expected output of the current image:

```
FreeRTOS on i.MX RT1176 Cortex-M7, 400000000 Hz
  Reset   power-on
modem: placeholder role, no tasks yet
Starting the scheduler (watchdog 1000 ms)
  M4      start not implemented yet on this platform
```

The current source starts the M4 and relays its log, provides USB device
and host setup, SD storage and the shared audio/control interfaces. The
M7 starts the EVK's 64 MB SDRAM on SEMC
(`platform/imxrt1170/cm7/sdram_semc.c`), where the modem's transmit storage
lives, and runs the same receive/render role as the DK1 A7. This package
cross-builds the M7/M4 images in Debug and Release; it does not newly
qualify SDRAM, real-time modem load or the connected radio on hardware.
See the [support matrix](docs/public/build-and-test.md) for that boundary.

## Remaining hardware and feature work

* Qualify the complete RT1170 modem path on the board, including SDRAM,
  clock/cache configuration, both USB ports, SD storage and radio audio.
* Extend update mode to stage 1 with an interrupted-update recovery plan;
  the current UART utility updates stage 2 and M4 images.
* Add the AUX codec path if required; USB radio audio is implemented.
* Bring up A7 core 1 only when there is a concrete second-core workload.

The shared receive rings, A7 decoder, transmit handoff, sounding, calls
and station link control are already implemented. Their current behavior
and prior bench observations are described in the service and role guides.
