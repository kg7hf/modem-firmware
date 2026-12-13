# Licences and source origins

Firmware-owned code and documentation are Copyright (C) 2026 Paul R.
Decker, licensed under GPL-3.0-or-later; see [COPYING](COPYING). File-level
notices identify retained third-party portions. The grant does not replace
upstream terms or claim ownership of vendor code.

| Component | Source and retained terms |
|---|---|
| FreeRTOS kernel | Public pinned dependency; MIT notice remains in its source tree |
| TinyUSB, including the modified `services/radio_host/usb/ehci_fixed.c` | MIT, Ha Thach and contributors; existing file notice retained |
| Arm CMSIS-Core(A), Core(M), ST device headers | Apache-2.0; exact revisions and licences in [CMSIS README](third_party/cmsis/README.md) |
| NXP RT1176 device headers | BSD-3-Clause; [source revision](third_party/nxp-device/README.md) and licence retained |
| FatFs | ChaN's retained terms; [source revision](third_party/fatfs/README.md) and licence retained |
| DK1 DDR register setup and `ddr3l_dk1.h` | ST BSD-3-Clause option from its dual grant; complete ST notice retained in the files |
| DDR clock mode / AXI clock gating input | [4ms MP1-Boot](https://github.com/4ms/mp1-boot/tree/c8d2516c6d42bbd60f3c1b35f237546bdc2d18ce), `src/drivers/ddr/stm32mp1_ram.cc`; Copyright (c) 2022 Dan Green, [MIT text](third_party/notices/MP1-Boot-MIT.txt) |
| SK-AM64 (AM6442) support: register addresses and fields, TI-SCI messages, boot image formats | Written by Paul R. Decker under GPL-3.0-or-later from TI's AM64x technical reference manual and its MCU+ SDK 09.01.00.41 (BSD-3-Clause) used as references for those facts; no TI source text is retained (see below) |
| Initial STM32MP157 A7 board support | Locally authored `CORTEX_A7_STM32MP157_DK_GCC` demo, created 2026-11-26; Copyright (c) 2026 CORTEX_A7_STM32MP157_DK_GCC demo contributors, [MIT text](third_party/notices/A7-demo-MIT.txt) |

The A7 demo was created locally against the existing FreeRTOS ARM_CA9
kernel port. It was not an upstream FreeRTOS demo or a published upstream
revision. Earlier wording calling it a “community demo” described its
local folder, not its publication status. The retained MIT notice covers
its startup, linker scripts, FreeRTOS configuration, GIC, timer, UART,
board/LED and debug setup, including their later firmware descendants.
The derived firmware files also identify Paul's changes under GPLv3 or
later. No claim is made that these pieces were authored by Amazon or ST.

The SK-AM64 files (`platform/am64x`, `boot/am64x`, `board/sk-am64`) were
compared on 2026-12-13 against TI's MCU+ SDK for AM64x 09.01.00.41 (its
`source`, `tools/boot` and boot and hello-world examples), the pinned
FreeRTOS kernel and TinyUSB: every run of 12 tokens carrying at least four
identifiers that occurs in at most three reference files. No TI text was
found. The only matches were TinyUSB's host-driver API (filling its
`hcd_event_t` as its own inline helpers do) and standard FreeRTOS
configuration names. TI's bootloaders, system firmware and SDK are not in
this repository: `boot/am64x/tools/make_sbl_gp.py` packages the user's own
copies.

The owned modem core, radio driver and OS framework are separately
prepared public source dependencies with their own COPYING files. Their
source-tree identities are recorded by `tools/prepare_dependencies.py`.
The public release process must publish reviewed dependencies first and
record real public revision pins; private Git object IDs are not public
release pins.
