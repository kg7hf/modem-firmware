<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Build and test the public firmware source

This package contains the station, modem integration, the board ports,
boot and recovery tools, host tests and debugging setup for three boards. Its implemented
waveform is 2G ALE. The public core also retains its existing M110A/B
serial-tone scope, but this firmware does not advertise an operational
M110 station. No 3G/4G firmware or private modem family is needed to build it.

A cross-build checks compilation, linking, memory placement and image
construction. It does not establish that a board, radio, SD card or USB
audio path works. Hardware instructions are retained for owners to use
explicitly; none of the build or host-test commands below flashes a board.

## Source and dependencies

Use these compatible public source revisions. Clone the three repositories
beside this checkout, then select the exact commits before preparing dependencies:

| Project | Public repository | Revision |
|---|---|---|
| Core | [modem-core](https://github.com/kg7hf/modem-core) | `066305602abefad3599f15b6dbbbc1760db6f089` |
| Radio | [radio-control](https://github.com/kg7hf/radio-control) | `d525c0f48e4677a3689ad046e6f09810e2899174` |
| Framework | [os-frameworks](https://github.com/kg7hf/os-frameworks) | `2e42869aaee7b96a6373931da098ac04462aaae5` |

```sh
git clone https://github.com/kg7hf/modem-core.git ../modem-core
git -C ../modem-core checkout 066305602abefad3599f15b6dbbbc1760db6f089
git clone https://github.com/kg7hf/radio-control.git ../radio-control
git -C ../radio-control checkout d525c0f48e4677a3689ad046e6f09810e2899174
git clone https://github.com/kg7hf/os-frameworks.git ../os-frameworks
git -C ../os-frameworks checkout 2e42869aaee7b96a6373931da098ac04462aaae5
```

These are public commits, not private development submodule revisions. An update
to another dependency version requires rebuilding and retesting the firmware.

A source export has no build outputs. A public Git checkout may instead
be supplied: preparation takes its committed `HEAD`, ignoring dirty and
untracked files. Check out the release's exact public revision first.
Preparation does not download the owned projects or silently fall back to
private repositories. It records their file counts and a SHA-256 of each
path/content set in `dependency-sources.json`. That identifies the bytes
actually used without recording a personal path or private revision.

From the firmware source root:

```sh
python -B tools/prepare_dependencies.py --core ../modem-core --radio ../radio-control --framework ../os-frameworks
```

The three arguments are required directories. The tool installs them into
`externals/modem-core-full`, `externals/radio-control-full` and
`externals/os-frameworks`. These historical directory names are CMake
layout details; they do not select private repositories. All supplied
public source files, tests, docs and licence texts are kept. Generated
caches, compiled files and links in an unpacked owned source tree are
errors. Existing dependencies must be byte-identical before reuse.

The same command fetches only these public vendor revisions:

| Dependency | Repository | Revision |
|---|---|---|
| FreeRTOS kernel | `https://github.com/FreeRTOS/FreeRTOS-Kernel.git` | `89592801dd8b73329a7583719b7e3567b50910e5` |
| TinyUSB | `https://github.com/hathach/tinyusb.git` | `dae3f9a366bfcddbf9dcf1b48d7500286a849539` |

For an offline build, add `--vendor-cache ../vendor-checkouts`, containing
Git repositories named `freertos-kernel` and `tinyusb` with those objects
already present. Only the pinned objects are read; checkout changes are
ignored. Safe vendor links to tracked in-tree files are materialized with
the target's exact bytes so Windows does not need symlink privileges.
Escaping, cyclic and missing links fail. Vendor notices remain intact.

If source preparation fails, its error names the missing or differing
input. Repair that input and use a fresh candidate or remove only the
failed dependency directory after inspecting it; the tool never deletes
an existing tree. Do not use a private development checkout as a public
source substitute.

## Software prerequisites

Use Arm GNU GCC with C++23 `std::expected` support, CMake 3.25 or newer,
Ninja, Git and Python 3.9 or newer. NumPy is not required. Set `ARM_GCC_DIR`
to the compiler's `bin` directory, or put `arm-none-eabi-gcc` on PATH.
Python is required for the DK1 boot images; configure prints a warning if
it is absent, and that reduced build is not the complete package.

The SK-AM64 presets also need LLVM's `clang`, `ld.lld` and `llvm-objcopy`
on PATH: the bring-up self-test carries a small Cortex-A53 probe, and the
Arm GCC has no AArch64 target. Configure stops with a message if they are
missing. Building the SK's images needs nothing from TI. Booting them does:
TI's SK bootloader images are not in this repository, and
`boot/am64x/tools/make_sbl_gp.py` packages them from TI's MCU+ SDK for
AM64x (09.01.00.41) and TI's GP system firmware, with OpenSSL
([boot/am64x/README.md](../../boot/am64x/README.md)).

The host suites need a C++23 GCC or Clang compiler and public Catch2
revision `317ac1ed4c0bb6e6b91eafc817e05c488feffcb3`. CMake fetches that
revision; for offline use, pass
`-DFETCHCONTENT_SOURCE_DIR_CATCH2=/path/to/that/Catch2/source` to both
host configurations. Host tests use fakes, not serial ports or radios.

## Cross-build all supported configurations

```sh
cmake --preset dk1-debug
cmake --build --preset dk1-debug --parallel 2
cmake --preset dk1-release
cmake --build --preset dk1-release --parallel 2
cmake --preset evk-debug
cmake --build --preset evk-debug --parallel 2
cmake --preset evk-release
cmake --build --preset evk-release --parallel 2
cmake --preset sk-debug
cmake --build --preset sk-debug --parallel 2
cmake --preset sk-release
cmake --build --preset sk-release --parallel 2
```

| Board | Images and outputs | Implementation and validation boundary |
|---|---|---|
| STM32MP157D-DK1 | `cm4.elf`, `ca7_core0_ddr.elf`, FSBL, stage-2 and M4 images, generated SD-card image and debugger-loaded card-writer image | M4 runs USB/audio/control and the station; A7-0 runs receive/render. Earlier DK1 bench work is described in service docs. This package's software checks do not repeat that hardware work. A7-1 stays parked. |
| MIMXRT1170-EVK | `cm4.elf`, `cm7.elf` and binaries, M4 image carried by M7 | M4 io/control, M7 modem, USB, SD, M4 start and SDRAM code are present. Cross-build support is advertised. The modem render/SDRAM path is not claimed newly bench-qualified; validate clock, memory, USB, audio and radio operation on the actual board. |
| SK-AM64 (AM6442) | `r5f0_0.appimage` (R5FSS0-0, carrying the M4F image), the bring-up self-test `r5f_selftest.appimage` | R5FSS0-0 runs the modem role (2G ALE render and receiver); the M4F runs io (USB host through its own xHCI driver) and control (PC link, settings in the board EEPROM). Bench-tested on one SK (AM6442 SR1.0, GP, S grade) with an FT-817 on a Digirig: CAT, scan, transmit into a dummy load, unplug and replug, on-air reception and a modem-terminal session. GP parts only; the A53s carry no decoder yet. |

The normal build creates image **files** only. Targets such as the card
writer are built as firmware; they are not launched. Debug launch tasks,
`fsbl_update.py`, `ale1_probe.py` and card-writing helpers are separate
operator actions. Read their usage and select your own board and port.

## Run the useful host checks

```sh
python -B -m unittest discover -s tests -p test_dependencies.py
cmake -S services/ale_station/tests -B build/host-station -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/host-station --parallel 2
ctest --test-dir build/host-station --output-on-failure
cmake -S services/radio_host/tests -B build/host-radio -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/host-radio --parallel 2
ctest --test-dir build/host-radio --output-on-failure
```

The station suite covers wire encoding, settings and station behavior, call and
scan restoration using the real public core link logic. The radio suite
runs the actual service against hardware/task doubles and the public OS
framework. Assertions are preserved; unavailable dependencies are not a
reason to report skipped tests as a pass.

[The modem-role guide](../../roles/modem/README.md#checking-it-against-the-pc)
provides the complete C++23 command for `tx_selftest_host`. Run it to compare
the sounding and scanning-call symbol/sample digests with an image's
startup log. This is a deterministic render check, not RF validation.
The core, framework and radio source packages keep their own independent
test suites and instructions as well.

## Debugging and device utilities

The checked-in VS Code files keep the build/debug workflow. Configure
`modemA7.toolchainBin`, OpenOCD paths and script directories for your
installation; set `modemA7.consolePort` explicitly. CMake and Ninja default to PATH; set their optional directory overrides
to absolute paths if needed. No nested variable expansion is required.
A standalone `hold_stage1.ps1` call requires its `-Port` argument.

Use `python boot/stm32mp15/tools/fsbl_update.py --help`,
`python services/ale_station/tools/ale1_probe.py --help` and the SK's
`boot/am64x/tools/*.py --help` for device commands.
Their serial operations need pyserial and a deliberate device connection.
The pure image constructors in `boot/stm32mp15/tools` use the standard
library. See the root README's boot, update and recovery sections before
using any tool that writes a device.

## Licences

Owned source and documentation: Copyright (C) 2026 Paul R. Decker,
GPL-3.0-or-later. [Third-party origins](../../THIRD_PARTY.md) lists the
retained MIT, BSD and Apache notices. Do not replace vendor licences with
the project licence when packaging source or binaries.
