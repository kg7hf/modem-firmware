# AM64x boot: TI's bootloader as stage 1, and the bring-up self-test

On the AM64x the chip's own system firmware (TI's SYSFW, on the device
manager core) owns clocks, power, firewalls and the other cores. Stage 1 is
therefore TI's bootloader (the MCU+ SDK's SBL), not ours: it runs on
R5FSS0-0, loads the system firmware, trains the LPDDR4, sets the core clocks
and loads an *application image* (`.appimage`) into the cores. That is the
counterpart of the DK1's stage 1 (`boot/stm32mp15/fsbl`).

The SK-AM64 has no SD card fitted, so for now everything loads over the boot
ROM's UART boot on J11 into RAM. A power cycle forgets it. OSPI boot comes
later.

| Item | What it is |
|---|---|
| `selftest/` | `r5f_selftest`: bare metal on R5FSS0-0, the bring-up self-test (below) |
| `tools/make_appimage.py` | packs ELF files into an application image (TI's RPRC and multicore layout, no Node.js or SDK needed) |
| `tools/uart_load.py` | sends TI's UART bootloader and an application image to the boot ROM, then shows the console |
| `tools/jtag_reset.py` | warm-resets the chip over the on-board XDS110, so the ROM asks for an image again |
| `tools/flash_dump.py` | copies a range of the OSPI flash to a file through the running self-test, CRC-checked |
| `tools/flash_write.py` | writes a file into the OSPI flash through the running self-test: erase, program, read back |
| `tools/make_sbl_gp.py` | packages TI's SK UART or OSPI bootloader for a GP part (TI ships them prebuilt for HS-FS only) |
| `debug/sk_am64_xds110.cfg` | OpenOCD configuration for the XDS110 (CMSIS-DAP over HID) |

## The self-test

`r5f_selftest` runs from MSRAM (0x70080000; TI's bootloader holds
0x70000000-0x7007FFFF while it loads), with its vectors in the core's ATCM
at 0. No interrupts, MPU or caches: everything polls. It prints what the
chip is, then takes commands on the console, one per line, without echo:

| Command | What it does |
|---|---|
| `i`, `info` | the report below |
| `c` | the system firmware's version and every core's clock; `c a53 MHZ` sets the A53s |
| `t`, `ddr` | tests all 2 GiB of DDR (destroys it, about a minute) |
| `bw` | read, write and copy rates of DDR and MSRAM from the R5F |
| `cores` | starts the M4F and A53 0 with their probes: identity, measured clock, DDR test and rates (once per boot) |
| `b flash`, `b uart` | boot from the flash or UART next, without the switches |
| `f`, `flash` | the OSPI flash's JEDEC ID, its SFDP header and status |
| `s`, `scan` | reads all 64 MiB: the CRC-32, and the 4 KiB-aligned ranges that are not erased (about 2 minutes) |
| `d OFFSET LENGTH` | dumps flash bytes (hex arguments) for `tools/flash_dump.py` |
| `e ADDRESS` | erases the 256 KiB block at ADDRESS |
| `w OFFSET LENGTH CRC32` | takes LENGTH bytes into DDR after `SEND`, checks the CRC-32, erases the blocks, programs and reads back, for `tools/flash_write.py` |
| `r`, `reset` | warm reset: back to the boot ROM |
| `?`, `help` | the list |

The report:

```
AM64x self-test on R5FSS0-0
  Build   modem-firmware-full 0.1.0 ...
  MIDR    0x411fc153   MPIDR 0xc0000000
  Part    AM6442 feature F, SR1.0, JTAGID 0x0bb3802f, JTAG_USER_ID 0x328cc4e4
  Grade   S (rated A53 1000, R5F 800, M4F 400 MHz), GP, no functional safety, -40 to 105 C, package ALV
  Boot    DEVSTAT 0x00000c3b
  Reset   0x00203000 DMSC cold DMSC warm software MAIN warm (MAIN)
  Image   0x70080000 - 0x700870d0
selftest ready
```

- **Part and grade** come from `JTAGID` (silicon revision) and
  `JTAG_USER_ID` (part, feature code, speed grade, security, temperature,
  package), decoded with the datasheet's tables. The speed grade field holds
  the grade's letter as its position in the alphabet (K = 11, S = 19).
- **Reset** is the MCU control MMR's `RST_SRC`. Its bits are sticky
  (write-1-to-clear) and the self-test only reads them, so they accumulate
  from power-on.
- **`r`** warm-resets the MAIN domain (`RST_CTRL.SW_MAIN_WARMRST = 6`, after
  unlocking partition 6). The boot ROM runs again with the boot mode latched
  at power-on, so on UART boot it asks for the next image.

### Clocks

TI's system firmware owns the clocks; the self-test asks it through TI-SCI
(`selftest/ti_sci.cpp`: the DMSS secure proxy, polled, as R5FSS0-0's
non-secure host 36 on threads 3 and 2). `c` prints its version and every
core's clock, and measures this core's against the GTC with the R5F's
cycle counter; `c a53 MHZ` sets the A53 cluster's clock. On 2026-12-12,
under TI's UART bootloader:

```
  SYSFW   9.1.1--v09.01.01 (Kool Koala), version 9.1.1, ABI 3.1
  A53 0    1000.000 MHz
  A53 1    1000.000 MHz
  R5F 0-0   800.000 MHz      (0-1, 1-0, 1-1 the same)
  M4F       400.000 MHz
  DDR PLL   400.000 MHz      (LPDDR4-1600)
  OSPI ref  200.000 MHz      (TI's OSPI bootloader sets 166.67 MHz)
  GTC       225.000 MHz
  R5F 0-0 measured (cycles against the GTC)  800.003 MHz
```

Every core is at the S grade's maximum. The A53s are at 1 GHz because TI's
bootloader only sets the clocks of the cores it loads: it sets the A53s
to 800 MHz when it loads them (`Bootloader_socCpuSetClock` defaults).
So the boot core starts the A53s itself, or sets 1 GHz after the
bootloader has. The VDD_CORE of 0.75 V on the SK carries every speed
grade's maximum (datasheet, Speed Grade Maximum Frequency).

### Memory: MPU, caches, DDR test, bandwidth

At start the self-test sets the R5F's MPU (`selftest/r5f_mpu.cpp`):
everything device and never executed, then the ATCM and BTCM, MSRAM and
the 2 GiB DDR as normal write-back memory, and turns on both caches. The
OSPI window and its FIFO stay device memory, so flash reads are never
stale.

`t` tests all 2 GiB of DDR (`selftest/ddr_test.cpp`, destroys it):
walking 1 and 0 on the data bus and a distinct value at every
power-of-two offset, with the data cache off so each access reaches the
DDR; then every word written with a value unique to its address and read
back, then the complement, cached. On 2026-12-12: all PASS in 63 s.

`bw` measures from this core (64-bit accesses, at -O2 in every build):

| | DDR cached | DDR uncached | MSRAM cached | MSRAM uncached |
|---|---|---|---|---|
| read | 131 MB/s | 35 MB/s | 376 MB/s | 115 MB/s |
| write | 800 MB/s | 774 MB/s | 911 MB/s | |
| copy | 101 MB/s | | 364 MB/s | |

The R5F streams DDR slowly: each line fill crosses the interconnect and it
has no prefetcher. Its working data belongs in TCM and MSRAM; bulk DDR
work belongs on the A53s.

**MSRAM that is not ours:** 0x70000000-0x7007FFFF holds TI's bootloader
while it loads, and the last 128 KiB, 0x701E0000-0x701FFFFF, belongs to
the device manager's firmware at run time (SDK memory map page). Writing
there stops TI-SCI from answering until the next reset; the self-test's
first bandwidth run did exactly that.

### The other cores

`cores` starts the M4F and A53SS0-0 from the R5F through TI-SCI, with
small probes the self-test carries (`selftest/m4f_probe/`, built with the
same arm-none-eabi GCC; `selftest/a53_probe/`, built with the installed
LLVM clang, since that GCC has no AArch64 target). The steps follow TI's
bootloader (`selftest/cores.cpp`):

- **M4F:** request the processor; power it with its reset held; write
  every word of its IRAM and DRAM once (their ECC), copy the probe into
  IRAM (SoC 0x05000000); map its local 0x80000000 to DDR 0x90000000 (RAT
  region 0, SoC 0x05FF0000); release the reset and the processor.
- **A53:** request the processor; power the cluster; copy the probe to
  MSRAM 0x70160000; set the boot vector there; power the core (which
  starts it); release the processor.

Each probe fills a mailbox (`selftest/probe_mailbox.hpp`: the M4F's DRAM,
MSRAM 0x70150000 for the A53) with its identity, a DDR test and its
timings in its own cycles, then keeps publishing its cycle counter, which
the R5F samples against the GTC to measure its clock. On 2026-12-12:

```
  M4F     id 0x410fc241, affinity 0x00000000, EL0, control 0x00000000
  M4F       400.001 MHz
  M4F     DDR 1 MiB at 0x90000000 PASS
  M4F     DDR write 83 MB/s, read 9 MB/s, copy 7 MB/s
  A53 0   id 0x410fd034, affinity 0x80000000, EL3, control 0x00c5183d
  A53 0    1000.004 MHz
  A53 0   DDR 32 MiB at 0xa0000000 PASS
  A53 0   DDR write 2101 MB/s, read 1201 MB/s, copy 814 MB/s
```

The A53 reads DDR nine times faster than the R5F; the M4F, without a data
cache and across the MCU-to-MAIN bridge, is for its own SRAM. Two A53
details the probe needed: `CPUECTLR_EL1.SMPEN` set before the MMU and
caches, and its code in cacheable memory (instruction fetches from
non-cacheable memory are not cached; the mailbox line is cleaned with
`DC CVAC` after each update instead).

### The OSPI flash

The SK's flash is an Infineon S28HS512T (64 MiB) on OSPI0
(`selftest/ospi_nor.cpp`). TI's UART bootloader leaves the controller
powered but its pads in GPIO mode; the self-test muxes them and runs the
flash as plain single-bit SPI, the state it wakes in. It reads the ID and
status through the controller's command interface and the contents through
the memory-mapped window at 0x60000000, with the 4-byte-address read
command, at the reference clock / 8. The fast octal DDR mode is the OSPI
bootloader's.

```
  Flash   JEDEC ID 34 5b 1a 0f 03 90 (S28HS512T), status 0x00, OSPI clock reference / 8
  SFDP    signature ok, revision 1.8, 6 parameter headers; first: ID 0x00, revision 1.0, 20 dwords
```

On 2026-12-12 the flash held only two non-erased 4 KiB ranges: a test
pattern at 0 and TI's OSPI PHY-tuning pattern at 0x3FC0000 (the last 256
KiB block, where TI's bootloader looks for it). Both are backed up outside
this repository.

Programming goes through the controller's indirect write: one page program
(`0x12`, 4-byte address) per 256-byte page, never smaller pieces, because the
flash's ECC works on 16-byte units that must be programmed once. Erase is
the 256 KiB block (`0xDC`), followed by a check that every 4 KiB sector
reads erased (any the block erase skipped is erased with `0x21`).

## Booting from the OSPI flash

TI's layout (the SDK's `default_sbl_ospi.cfg`):

| Offset | Contents |
|---|---|
| `0x0000000` | the OSPI bootloader, `sbl_ospi.gp.tiimage` (`tools/make_sbl_gp.py ospi`) |
| `0x0080000` | the application image (`.appimage`) |
| `0x3FC0000` | the last block: TI's OSPI PHY-tuning pattern, read by the bootloader to tune the fast mode; `flash_write.py` refuses to erase it without `--tuning-block` |

With the self-test running from UART boot:

```
python boot/am64x/tools/flash_write.py COM11 0x0 build/sk-debug/sbl_ospi.gp.tiimage
python boot/am64x/tools/flash_write.py COM11 0x80000 build/sk-debug/r5f_selftest.appimage
```

### Which boot mode

The SK's flash boots in the ROM's **xSPI** mode (`BOOTMODE[6:3] = 1110`,
with SFDP discovery, `BOOTMODE[9] = 1`), as in TI's SK setting `0x0273`
(SDK EVM setup page). The ROM's plain OSPI mode (`0001`) reads the flash in
1S-1S-8S (command `0x8B`), which this Semper part does not answer: the ROM
gives up and falls back to the backup device. `BOOTMODE` (TRM 4.3):

| Bits | Meaning | UART boot | Flash boot |
|---|---|---|---|
| [2:0] | reference clock | 011 (25 MHz) | 011 |
| [6:3] | primary device (TRM Table 4-4) | 0111 UART | 1110 xSPI |
| [9:7] | primary configuration | 000 | 100 (SFDP) |
| [12:10] | backup device (Table 4-5) | 011 UART | 011 UART |

**Without touching the switches:** `MAIN_DEVSTAT[15:0]` holds the latched
`BOOTMODE` and is writable, and the ROM boots from what it holds on a warm
reset. So with the switches on UART, the self-test's `b flash` boots from
flash, and `b uart` (from an image running out of flash) goes back to UART
boot. A power cycle latches the switches again.

**From power-on:** the switches. SW3.k drives `BOOTMODE[8-k]` and SW2.k
drives `BOOTMODE[16-k]` (TI's tables, checked against the latched
`DEVSTAT`). From the UART setting above (`DEVSTAT 0x00000C3B`), flash boot is
**SW3.2 ON, SW3.5 OFF, SW2.7 ON** (`DEVSTAT 0x00000E73`); turn them back for
UART boot. The UART backup stays, so a flash without a valid bootloader
falls back to UART boot.

SW2.8 (`BOOTMODE[8]`) does not matter for either mode. On this board it
first latched 0 with the switch ON, later 1 (`DEVSTAT 0x00000F73` on flash
boot): a switch contact to keep in mind.

A flash boot prints TI's bootloader's profile, then the image:

```
DMSC Firmware Version 9.1.1--v09.01.01 (Kool Koala)
[BOOTLOADER_PROFILE] Boot Media       : NOR SPI FLASH
[BOOTLOADER_PROFILE] Boot Media Clock : 166.667 MHz
[BOOTLOADER_PROFILE] SBL Total Time Taken             :      78937us
Image loading done, switching to application ...
```

TI's bootloader leaves the flash in its fast octal DDR mode, but the warm
reset back into UART boot returns it to single-bit mode: the self-test,
loaded over UART after a flash boot, writes it again (proven 2026-12-12).

### Developing from flash

TI's UART bootloader receives the whole application image into a 384 KiB
buffer and refuses anything larger ("EXCD", `BOOTLOADER_APPIMAGE_MAX_FILE_SIZE`
in the SDK's `sbl_uart` example); the OSPI bootloader reads the image from
flash with no such limit. The FreeRTOS images outgrew the UART path on
2026-12-12 (the debug `r5f0_0.appimage` with the M4F's io and control is
416 KB), so they are developed from flash, with the switches left on UART:

```
python boot/am64x/tools/flash_boot.py COM11 build/sk-debug/r5f0_0.appimage
```

It warm-resets into UART boot over JTAG (`jtag_reset.py --uart` puts
`MAIN_DEVSTAT` back on UART, which a flash boot left on xSPI), loads the
self-test, writes the image at `0x80000`, sends `b flash` and shows the
console until `Starting the scheduler`. About 90 s for a 416 KB image;
`--sbl-ospi` also writes TI's OSPI bootloader at `0x0` (once, or after the
flash was erased). Once the image is in flash, `jtag_reset.py` (without
`--uart`) boots it again in a fraction of a second. A power cycle returns
to UART boot.

The clocks, the DDR test and the other cores are covered above; the
board-ID EEPROM now holds the station's settings (see "Settings storage"
below).

## Setting up the board

1. Boot switches for UART boot (SW2 ON at 5, 6, 8; SW3 ON at 3, 4, 5, 7, 8;
   every other position OFF), as in TI's SK guide.
2. Micro-USB to J11 (CP2105: the Standard port is MAIN_UART0, the console;
   the Enhanced port is MCU_UART0, the future PC link) and J12 (the XDS110).
3. Power on J8 from a USB-C source that offers 5 V at 3 A.

## Building and loading

```
cmake --preset sk-debug
cmake --build --preset sk-debug
python boot/am64x/tools/uart_load.py COM11 build/sk-debug/r5f_selftest.appimage --sbl <sbl_uart.gp.tiimage>
```

The build makes `build/sk-debug/r5f_selftest.elf` and
`r5f_selftest.appimage`. `uart_load.py` waits for the boot ROM: power-cycle
J8, or let it reset the chip first. `--reset` asks a running self-test (its
`r` command); `--jtag-reset` uses the XDS110 and works even when the image
hangs. It exits 0 once the image prints `selftest ready`.

`make_appimage.py` writes the same bytes as TI's `elf2rprc.js` and
`multicoreImageGen.js`: repacking the bring-up project's three images (one
R5, and an R5 with both A53s) gave identical files.

### The UART bootloader image

`sbl_uart.gp.tiimage` is TI's prebuilt SK UART SBL (MCU+ SDK 09.01.00.41)
with TI's GP system firmware and the SDK's default board configuration,
behind the ROM's X.509 header (TI's `rom_image_gen.py`, OpenSSL). It is not
in this repository: `tools/make_sbl_gp.py uart` packages it from TI's SDK
and GP system firmware; set `AM64X_SBL_UART` to it.

## JTAG

The XDS110's own debug interface needs TI's Windows driver, which is not
installed. Its CMSIS-DAP interface works over Windows' HID driver with ST's
OpenOCD (STM32CubeIDE), using `debug/sk_am64_xds110.cfg`. The XDS110 idles
with nTRST low, so the first scan reads all ones until `am64_connect`
releases TRST. AP 2 reaches the SoC memory map. SWD does not answer. A cable
on the J14 cTI header takes over the JTAG mux.

```
python boot/am64x/tools/jtag_reset.py --id   # JTAGID and JTAG_USER_ID
python boot/am64x/tools/jtag_reset.py        # warm reset
```

## The FreeRTOS images

`r5f0_0.appimage` is the one image to load. R5FSS0-0 runs the modem role
and carries the M4F's image (`m4f_iram.bin`, the io and control roles): it
powers the M4F and the devices it uses through TI-SCI, copies the image
into the M4F's IRAM, sets the M4F's RAT (MSRAM and DDR 1:1, the SoC's
peripherals at local 0xA0000000) and releases it
(`platform/am64x/r5f/m4f_start.cpp`). The M4F logs into a ring in the
hand-off block (MSRAM 0x701A0000); the R5F prints it with an `[M4] `
prefix.

The run light is LD11, the red LED beside the USER LED2 marking
(MCU_GPIO0_5). R5FSS0-0 flashes it, 100 ms on in every second, while its
scheduler runs, as the DK1 and the EVK flash theirs
(`platform/am64x/r5f/hal_r5f.cpp`).

The PC link is J11's Enhanced port (MCU_UART0, COM15 on the bench PC) at
115200 8N1, owned by the M4F (`platform/am64x/m4f/pc_link_uart.cpp`). The
CP2105 wires RTS and CTS to the SoC but not DTR, so the PC's RTS stands in
for the ALE1 protocol's DTR: asserted holds the stream open, deasserted is
a transport reset. A PC program must drive RTS as it drives DTR.

### Settings storage

The station's saved settings and radio setup live in the board's AT24C512C
EEPROM (I2C0, address 0x51), in its last 66 blocks of 512 bytes
(0x7C00 - 0xFFFF), so they survive a reset and a power cycle
(`platform/am64x/m4f/storage_eeprom.cpp`). The start of the EEPROM is TI's
board record, which nothing writes. The M4F drives I2C0 polled at 400 kHz;
R5FSS0-0 powers it and hands over its clock. A block takes about 35 ms to
write, so applying settings takes about 0.2 s. With the radio setup kept,
a reset while the radio is keyed is safe: the next boot binds the radio
again and unkeys it before anything else. If the EEPROM does not answer,
the region falls back to RAM and the log says so.

The OSPI flash is not used for settings: TI's bootloader leaves it in 8D
mode after a flash boot, and its 256 KiB erase takes about a second.

## The watchdogs

Each core has its own RTI, 1 s: RTI8 for R5FSS0-0, MCU_RTI0 for the M4F
(`platform/am64x/include/rti_watchdog.hpp`). An RTI cannot reset the chip
by itself on the AM64x: its violation goes to an ESM (ESM0 event 162 for
RTI8, MCU_ESM0 event 85 for MCU_RTI0), which resets the MAIN domain or the
whole device. A missed feed therefore ends where any warm reset does, in
the boot ROM: in UART boot mode it waits for `uart_load.py`, and the next
boot reports `Reset   watchdog`. The counters stop while a debugger halts
the core. Writes to an RTI over JTAG are ignored, so only the core itself
can provoke an expiry.
