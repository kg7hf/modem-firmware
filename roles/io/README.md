<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# roles/io: USB, radio and codec I/O

On the STM32MP157 the io role runs on the Cortex-M4 (`cm4.elf`). The M4 runs FreeRTOS (`GCC/ARM_CM4F` port) and TinyUSB 0.21.0. It is the
control and I/O processor:

* **Control plane:** radio control behind the radio abstraction (the IC-9100
  over CI-V and the FT-817 over CAT), the PC/DTE protocol, and supervision.
* **USB:**
  * device to the PC on CN7 (OTG/DWC2): CDC;
  * host to the radio on the USB-A ports (USBH/EHCI): CI-V and the second
    serial port (CP210x), and radio audio (USB Audio Class 1).
* **Audio:** the radio's USB audio now; the onboard codec (SAI2 + CS42L51,
  for a radio's AUX audio) to come. It feeds the A7 receiver through the shared ring
  in MCU SRAM.

On the DK1 the role runs in the `cm4` image (`board/stm32mp157d-dk1`). The
A7 core 0 image starts the M4 from its `cores` task, once its own scheduler
runs (`common/src/image_main.cpp` calls `hal::cores::start_secondaries()`;
on this chip that is `platform/stm32mp15/ca7/src/hal_ca7.cpp` and
`m4_control.c`): it opens the MCU memories and the USB DMA area to it
(ETZPC), prepares the USB PHY, copies the image (`cm4.bin` into RETRAM, the
time-critical audio path; `cm4_sram2.bin` into MCU SRAM2, the rest), and prints the
M4's log ring with an `[M4]` prefix.

The role reaches the hardware only through `hal::` (`common/include/hal`):
console, chip ID and USB controller set-up. It includes no chip header.
The image around it (start-up, heartbeat, FreeRTOS hooks and configuration)
is not the role's: `common/src/image_main.cpp` and
`board/stm32mp157d-dk1/images/cm4/FreeRTOSConfig.h`.

## Layout

```
roles/io/
  role.cmake                role_io_attach(image): the role's sources and TinyUSB, for the image's core
  io.cpp                    io::start(); log hooks for TinyUSB and the radio service
  usb/                      usb_device.cpp, usb_descriptors.cpp   CDC device to the PC (the device service; the PC link)
                            usb_host.cpp                          the host service
                            usb_pump.hpp                          a supervised service that runs one TinyUSB stack in slices
                            tusb_config.h                         the role's half of TinyUSB's configuration
platform/stm32mp15/cm4/
  startup/                  vectors, Reset_Handler (runs C++ constructors), fault report into the hand-off block
  src/                      system (FPU, VTOR, clock), log ring (m4_log.c), hal for the M4 (hal_cm4.cpp)
  usb/usb_port.cpp          hal::usb: PHY check, IRQ priorities, OTG and EHCI interrupt handlers
  usb/tusb_platform_config.h  the chip's half of TinyUSB's configuration
  usb/stm32h7xx.h           TinyUSB's H7 names mapped onto the MP1 OTG
  usb/hcd_stm32mp1_ehci.c   EHCI chip port: registers, IRQ, CONFIGFLAG
  STM32MP157DXX_CM4.ld
```

The radio and USB-host code is not in this role. It is in
`services/radio_host/`, which has no chip headers (`RADIO_HOST_*` in
`role.cmake`, see `services/radio_host/README.md`). That code covers:

* the radio abstraction;
* IC-9100 CI-V and FT-817 CAT through the shared radio driver;
* the radio service, an os-frameworks task the image supervises;
* the UAC1 host class;
* the fixed EHCI driver with siTD isochronous.

The io role provides `vRadioHostLog()`, in `main.cpp`, on top of
`hal::console`.

## Memory

| Region | M4 address | Use |
|---|---|---|
| RETRAM, 64 KB | 0x00000000 | vectors, code, read-only data (about 52 KB used) |
| SRAM1, 128 KB | 0x30000000 (alias) | data, bss, FreeRTOS heap (64 KB), main stack |
| SRAM3 | 0x10040000 | hand-off block shared with the A7 (`platform/stm32mp15/include/m4_handoff.h`), 16 KB log ring |
| SYSRAM top 32 KB | 0x2FFF8000 | `.usb_dma`: everything the EHCI reaches by DMA |

The EHCI cannot reach MCU SRAM at either address (Host System Error), so its
schedule and buffers live in SYSRAM. The A7 makes that area non-secure
(TZMA1) and keeps it out of its own image.

Debug builds still optimise (`-Os` libraries, `-Og` application) to fit RETRAM.

## The radio's USB tree

```
EHCI root port 1
  USB2514 (DK1 on-board hub, high speed, multi-TT)
    IC-9100: TUSB2046 hub (full speed)
      CP2102 10C4:EA60, serial "... A"   CI-V: control, PTT, tuner, data mode
      CP2102 10C4:EA60, serial "... B"   second port
      PCM2901 08BB:2901                  USB Audio Class 1 codec
```

Everything behind the TUSB2046 is full speed, reached by split transactions
through the USB2514's transaction translator.

## Status

| Part | Status |
|---|---|
| FreeRTOS, log to the A7 console, fault report | working |
| CDC device to the PC (COM port) | working: the PC link, with DTR as its transport reset (link/pc_link.hpp); the control role's ALE1 endpoint uses it |
| EHCI host, on-board USB2514 hub | working: hub enumerates, ports powered |
| CI-V over CDC-ACM, start-up unkey (RT1170 radio simulator) | working (2026-11-27): port at 19200 8N1 with DTR/RTS off, unkey confirmed by RX read-back, frequency read; unkey repeated after a disconnect |
| CI-V over CP210x (IC-9100) | working (2026-12-02): port A at 19200 8N1 with DTR/RTS off, unkey confirmed by RX read-back, frequency read; port B mounts too |
| siTD isochronous through the USB2514's TT, UAC2 host (RT1170 simulator, full speed) | working (2026-11-27): IN 192 B and OUT 96 B, 1 packet per ms each, 0 errors over 5000 packets; the 48 kHz clock read back. Sample content not checked: nothing reads the ring yet, and the simulator plays only after a tune |
| UAC1 host (IC-9100's PCM2901) | working (2026-12-02): receive and transmit, 2 ch at 48 kHz, 0 errors; the station reads ~48 k frames/s. Needs the 2048-byte enumeration buffer (its configuration descriptor is 1191 bytes) and takes the adaptive playback endpoint at the host's rate. **Not yet keyed on the air** |
| AUX codec audio (SAI2, CS42L51) | to do |
| Audio and control to the A7 modem cores | to do |

## On the MIMXRT1170-EVK

The role also runs on the RT1176's Cortex-M4 (`board/mimxrt1170-evk`, with
the control role), which the M7 starts (`platform/imxrt1170/cm7/m4_start.c`).
The M4 logs through a ring the M7 prints with an `[M4]` prefix, as on the
DK1. Both ports are ChipIdea controllers, each with its own PHY:

* USB_OTG1 (J20): the CDC device to the PC (TinyUSB's ChipIdea driver).
* USB_OTG2 (the connector labelled 18): the host for the radio (TinyUSB's
  ChipIdea host port with `ehci_fixed.c`). There is no hub on the board,
  so the radio's devices sit on the root port at full speed. The port's
  5 V switch follows its ID net, and the board drives that net low
  (`board::enable_host_vbus`), because the two OTG adapters tried here
  left ID floating.

The USB controllers cannot reach the M4's TCM, so `.usb_dma` is in OCRAM1
(`platform/imxrt1170/cm4/MIMXRT1176_cm4_tcm.ld`). Settings storage is RAM
for now (`hal_cm4.cpp`): Settings and the radio setup apply and read back
as on the DK1, and are forgotten at a restart.

Tested on 2026-11-29 with the FT-817 through its Digirig. Both of its
devices enumerated (CP2102 10c4:ea60; C-Media 0d8c:0012, UAC1, 48 kHz in
and out, 0 errors). The FT-817 setup bound CAT at 4800 8N2 and confirmed
receive by read-back. The radio's audio reached the M7's decoder (0 gaps,
0 drops, decoding at about 50% of real time). `ale1_probe.py PC_LINK_PORT --radio
ft817 --settings --scan --receive 60` passes. Not yet run: transmit, and an
on-air reception.

## On the SK-AM64

The role runs host-only on the AM6442's M4F (`board/sk-am64`, with the
control role), which R5FSS0-0 starts. The platform says so in
`platform/am64x/platform.cmake`: `PLATFORM_M4F_USB_DEVICE OFF` leaves out
the device stack and `usb_device.cpp` (`IO_USB_DEVICE=0`; the PC link is
the platform's UART), and `PLATFORM_M4F_TINYUSB_HCD` puts its own xHCI
driver (`platform/am64x/m4f/hcd_xhci.cpp`) in place of `ehci_fixed.c`.
USB0 is an xHCI with no interrupt wire to the M4F, so the driver is polled
every millisecond. `.usb_dma` is MSRAM (`platform/am64x/m4f/am64x_m4f.ld`).

Tested on 2026-12-12 with a Digirig on the Type-A port: its USB2412 hub
(high speed), the CP2102 (10c4:ea60, mounted as serial port 0) and the
C-Media codec (0d8c:0012, UAC1, feature units read and set) enumerated
through TinyUSB. On 2026-12-13 the audio streamed both ways through the
xHCI driver's implementation of the isochronous API (`ehci_iso.h`, 16 TDs
per stream): 48 kHz in (96-byte packets) and out (192-byte packets),
139,000 packets each way with 0 errors, overruns or underruns, and the
R5F's 2G ALE decoder received the full 48,000 samples a second (0 ring
gaps, 0 drops). On 2026-12-13 the FT-817 on the Digirig also passed CAT,
scan, transmit into a dummy load, an unplug and replug, and an on-air
reception.

## Behaviour that matters for safety

* **Unkey on every connection.** When the CI-V port enumerates (at boot, or
  when the radio is plugged in or re-enumerates), the radio service sends TX OFF
  unconditionally and confirms RX by read-back, retrying once a second up
  to five times. If
  RX is not confirmed, the state is "unknown" and keying is refused.
* **DTR and RTS stay deasserted.** On the IC-9100 either line can be set to
  key the transmitter or send CW. TinyUSB is configured never to raise them
  (`CFG_TUH_CDC_LINE_CONTROL_ON_ENUM` left undefined), and the radio service
  clears both explicitly when it opens the port.
* **Read-back.** Frequency, mode and tuner settings are read back after
  being set. A mismatch is an error, not a success.
* **No "start tuning".** The tuner is only switched in or out of line. CI-V
  1C 01 02 transmits and is never sent.
* **Software TX limit.** A transmission longer than 5 minutes is unkeyed.
  The radio service checks it every 100 ms. Every USB request it
  makes has a time limit (`services/radio_host/usb/usb_request.h`), because TinyUSB's
  blocking requests have none.
* **Idle RX before any change.** Frequency, mode and tuner commands first
  confirm by read-back that the radio is receiving. The radio may be
  transmitting for some other reason, such as the front panel or VOX. Then
  the command is refused and the state becomes "unknown", and this
  software never unkeys a transmission it didn't start.
* **One owner for radio control.** Everything that talks to the radio's
  CI-V runs on the radio service's task: its own work (start-up unkey,
  reconnection, the TX limit) and the station's scan steps, which the
  station asks for through the radio tuner (`link/radio_tuner.hpp`). The
  steps are radio-control-full's `ChannelControl`, as in modem-terminal:
  with a parked TX frequency, VFO B is parked there with split on and the
  scan runs on VFO A; the tuner is out of line while receiving.
* **Audio only at a verified 48 kHz.** The device must accept the 48 kHz
  request, and any rate it reads back must be 48 kHz. Otherwise the streams
  don't start. A start that overlaps the device's removal is discarded.
* **A hung radio service stops the watchdog.** The service is supervised by
  the M4 image's os-frameworks supervisor. If it stays silent for more than
  8 s (its longest bounded handler, a serial port's mount, is a few seconds),
  the M4 stops feeding its watchdog (WWDG1).
* **Lost connection events are recovered.** When an event can't be queued,
  the radio service reconciles its ports and audio with the USB devices that
  are present.

## TinyUSB changes (in our files, not the submodule)

TinyUSB's EHCI driver is written for NXP's EHCI. Our copy,
`services/radio_host/usb/ehci_fixed.c`, fixes it for a standard EHCI and keeps
NXP's paths for the RT1170. Each change is marked `MODEM:`.

1. The frame-list size field used an undefined name.
2. The periodic schedule assumed an 8-entry frame list. With a standard
   256-entry list, the interrupt handler ran off the end of its array and
   looped forever.
3. The port speed came from NXP-only bits, so a high-speed hub was treated as
   full speed.
4. Split transactions named the device's immediate parent hub. Behind the
   IC-9100's full-speed hub, they must name the high-speed hub that has the
   transaction translator.
5. Isochronous streams (siTD) are new.

Also in our files:
* CONFIGFLAG is set in the chip port. Without it, every port stays with the
  companion controller.
* TinyUSB's debug log goes into the M4 log ring. `CFG_TUSB_DEBUG` is 1 by
  default, which prints TinyUSB's errors only. Level 2 traces host
  enumeration, but it overflows the 16 KB ring and the `radio:` and
  `audio:` lines are lost, so use it only to debug USB. Level 0 removes the
  log.
