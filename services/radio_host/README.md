<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# services/radio_host: the radio's USB, on any platform

The code between TinyUSB and the modem that talks to a radio over USB. It
has no chip headers. Today one image builds it: the io role on the
STM32MP157's Cortex-M4 (`roles/io/`, `cm4.elf`, carried inside the A7 core 0
image). Another platform can build it by providing what is listed below.

```
services/radio_host/
  radio_host_port.h         what a platform provides (one log function)
  sources.cmake             the source list each platform includes
  radio/  radio_control.h   radio control interface (key, unkey, frequency, mode, tuner)
          radio_audio.h     radio audio interface (mono int16 receive and transmit)
          radio_civ.cpp, .h, .hpp  the radio's control: radio-control-full's IcomCiv and ChannelControl
          radio.h           the radio: serial-port reports in, control and audio out
          radio_service.cpp the radio service, an os-frameworks task (supervised),
                            and its receive forwarder (radio::Receiver, its own task)
          radio_link.c, .h  its work: the radio's serial ports, start-up unkey, TX limit
  usb/    usb_host_events.c TinyUSB host callbacks: enumeration log, serial ports to the radio service
          usb_audio_host.c  USB Audio Class 1 and 2 host class, full speed (TinyUSB has none)
          ehci_fixed.c      TinyUSB 0.21's ehci.c, fixed, plus siTD isochronous streams
          ehci_iso.h        the isochronous stream API
```

## What a platform provides

See `radio_host_port.h`. In short:

- FreeRTOS, with `FreeRTOSConfig.h` on the include path.
- TinyUSB 0.21 host, with `tusb_config.h` on the include path. It must
  enable CDC host with CP210x, and at least two hubs.
- The chip's EHCI port: `hcd_init`, `hcd_int_enable` and `hcd_int_disable`.
  It calls `ehci_init()` and sends the EHCI interrupt to
  `tusb_int_handler()`.
- A task that runs the host stack: `tuh_task()`, or `tuh_task_ext()` in
  bounded slices (the io role's supervised host service, roles/io/usb/usb_pump.hpp).
- `CFG_TUH_MEM_SECTION`: memory the EHCI can reach by DMA. If the chip has
  a data cache, that memory must be non-cacheable.
- `vRadioHostLog()`.

The platform builds `RADIO_HOST_EHCI_SOURCE` in place of TinyUSB's
`src/portable/ehci/ehci.c`.

## EHCI flavours

`ehci_fixed.c` works on two kinds of EHCI:

- **The STM32MP1's standard EHCI.** Full-speed devices are reached only
  through a high-speed hub's transaction translator (TT).
- **NXP's ChipIdea controller (RT1170).** A full-speed device on the root
  port uses the controller's built-in TT. The ChipIdea-specific code from
  TinyUSB's original file is kept under `TUP_USBIP_CHIPIDEA_HS`.

Every change from TinyUSB's file is marked `MODEM:`; the file's header
lists them.

## Radios

The radios this firmware drives are a catalog in
`radio_select_service.cpp`: for each model its control protocol, the baud
rates and stop bits it takes, its default CI-V address, its tuner and audio
paths, and the USB devices that carry its control port. Which one is bound
is the **radio setup**, chosen from modem-terminal (ALE1 1.1 ReadRadio and
ApplyRadio, `docs/design/radio-selection.md`) and saved on the card:

- **Automatic** (the default): bind by USB identity, among the models the
  board recognises by it alone (the IC-9100 and the simulator).
- **A model:** bind only a device that model accepts, with its driver and
  the chosen baud and stop bits. The FT-817 is never automatic: its
  Digirig's CP2102 has the IC-9100's USB identity.

Nothing is bound until the control role has handed over the saved setup at
start; a new setup ends the binding through the checked unkey and binds the
attached devices again (`prvRebind`, radio_link.c). The radio's audio is
found by class, on whatever device it is: USB Audio Class 1 or 2, full
speed, PCM 16-bit, 48 kHz.

| Radio (model) | Serial | Control | Audio |
|---|---|---|---|
| Icom IC-9100 (1) | two CP2102s, 10C4:EA60, serial ending A (control) and B | CI-V at 7C, 19200 (4800, 9600) | PCM2901, UAC1 |
| Yaesu FT-817 (2), through a Digirig Mobile | one CP2102, 10C4:EA60 | Yaesu CAT (`YaesuFt817`), 4800 (9600, 38400), 2 stop bits (1 works) | C-Media, UAC1; not yet tried on the board |
| RT1170 radio simulator (3; waveform-generator-full on the RT1170, radio build) | CDC-ACM on one composite device, 0xCAFE:0x4012, first port is control | CI-V at 7C (the subset modem-terminal uses) | UAC2, fixed 48 kHz clock |

The simulator is a second kind of radio, not an IC-9100 copy:

- **Generic paths:** it drives the CDC-ACM serial path, UAC2 audio, and a
  second radio profile.
- **USB speed:** it must be built with `-DWFG_ENABLE_CIV_EXTENSION=ON
  -DWFG_RADIO_FULL_SPEED=ON`. The DK1 then reaches it the way it reaches a
  radio, through the USB2514's transaction translator.
- **Audio:** it plays a chosen WAV file as the radio's receive audio, and
  records the transmit audio to its SD card.

Adding a radio:

- **A new model:** a catalog entry and its USB identities in
  `radio_select_service.cpp`, with a new model number (never reused; the
  wire's). Mark it `usb_auto` only if no other radio shares its identity.
- **A new control protocol** (Kenwood): implement it in radio-control-full
  (`externals/radio-control-full`, shared with modem-terminal) as a
  `radio_control::Radio`, bind it in `radio_civ.cpp` the way `IcomCiv` and
  `YaesuFt817` are, and add the protocol to `radio_select::Protocol`. The
  station's steps (`ChannelControl`) need no change: they use only `Radio`
  and the radio's `Capabilities`.
- **Audio that is not USB audio** (the AUX codec): implement
  `RadioAudioOps_t`.

The station reaches the radio only through the radio tuner (`link/radio_tuner.hpp`), and the modem's audio only through `xRadioGetAudio()`.

A transmission goes through the radio tuner too: the radio service keys on
the held channel (`ChannelControl::prepare_key`, `Radio::key`), streams the
samples A7-0 rendered into the USB audio ring every 2 ms (the ring holds
85 ms), waits for it to drain, then unkeys and restores the scan's receive
arrangement (`recover_receive`, `restore_scan_receive`). An abort, the
radio's audio going, or the samples not playing in time cut it short
through the same unkey.

Receive recovery gets at most three attempts. The first follows the end
of playback or a failed key; later attempts wait 100 ms after the preceding
failure. Each attempt uses the driver's existing bounded exchanges. The
service submits no more audio and keeps the request and sample buffer until
both unkey and the scan's receive arrangement are confirmed. The tuner is
not ready for a new tune, scan cleanup or transmission in that interval,
even if unkey succeeded but restoring split mode did not. After confirmed
recovery, the service releases that ownership before publishing the result.
The station can then observe completion and readiness in that order; the
worker finishes the publication before dispatching a newly queued command.

If the third attempt fails, the required radio task returns
`osfw::Error::effect_unknown`. The real `TaskCore::run` records that fault
through `BasicWatchdog`; `BasicWatchdog::feed_cycle` then excludes hardware
watchdog feeds because the task has a fault. This uses the existing image
supervision policy, without claiming that a board reset has unkeyed the
external radio. The radio's own TX timeout and the unconditional unkey on
radio startup remain necessary. A task stop with unresolved recovery faults
rather than claiming quiescence. The station also keeps its render buffer
when its own transmit deadline requests an abort; only the radio's checked
result completes that operation.

The host regressions build the actual radio service and OS framework with
fake I/O and deterministic task storage. A test-only feeder port calls the
real `BasicWatchdog::claim_feeder_locked` and `feed_cycle` functions; it
counts successful board feeds before the required-task fault and verifies
that the fault blocks a subsequent feed within the feeder's own deadline.
The tests cover successful retry, exhaustion, failed key, abort, refusal of
a competing transmission while abort is pending, planned stop, and the
unchanged successful path. They do not establish physical unkey, reset
behavior or timing on a radio. Run them with a C++23 GNU host compiler:

```sh
cmake -S services/radio_host/tests -B build/radio-service-tests -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/radio-service-tests
ctest --test-dir build/radio-service-tests --output-on-failure
```

Receive audio goes the other way every 5 ms, in its own task
(`radio::Receiver`, task ID 6, priority above the radio service): the
radio's USB receive samples into the modem core's receive ring
(`link/rx_shared.hpp`; SRAM3 on the DK1). It is separate so the radio
service's blocking CI-V/CAT exchanges cannot stall it: in the service's
task, a scan preparation over an FT-817's 4800-baud CAT outlasted the USB
receive ring (341 ms) and dropped audio (SK-AM64, 2026-12-13). Nothing is
forwarded while the service owns a transmission (`transmission_owned`) or
the modem core renders (it is not decoding then), nor before its receiver
is up; each such stop starts a new ring segment, which the decoder treats
as a gap. A full ring drops samples, counts them, and marks one gap per
overflow.
