# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

"""Put an application image into the SK-AM64's OSPI flash and boot it from there.

TI's UART bootloader takes application images up to 384 KiB only (its
receive buffer, "EXCD" above that); the OSPI bootloader reads the image
straight from flash, with no such limit.  So images are developed from
flash:

    flash_boot.py COM11 build/sk-debug/r5f0_0.appimage

  1. a JTAG warm reset into UART boot (MAIN_DEVSTAT back to UART, so it works
     after a flash boot too);
  2. TI's UART bootloader and the bare-metal self-test over UART;
  3. the image written at 0x80000 through the self-test (flash_write.py);
     --sbl-ospi also writes TI's OSPI bootloader at 0x0 (needed once);
  4. the self-test's "b flash": MAIN_DEVSTAT to xSPI boot, warm reset; the
     OSPI bootloader loads the image from flash;
  5. the console until --expect appears (or --listen seconds pass).

The boot switches stay on UART: a power cycle returns to UART boot.
Needs pyserial and the JTAG set-up of jtag_reset.py.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import time
from pathlib import Path

import serial

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))

import flash_write  # noqa: E402
import uart_load  # noqa: E402

APP_OFFSET = 0x80000   # TI's default_sbl_ospi.cfg
SBL_OFFSET = 0x0


def run_tool(script: str, *arguments: str) -> None:
    subprocess.run([sys.executable, str(TOOLS / script), *arguments], check=True)


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("port", help="J11's Standard port (MAIN_UART0), e.g. COM11")
    parser.add_argument("image", type=Path, help="the application image (.appimage)")
    build = Path("build/sk-debug")
    parser.add_argument("--sbl", type=Path, default=Path(os.environ.get("AM64X_SBL_UART", build / "sbl_uart.gp.tiimage")),
                        help="TI's UART bootloader image")
    parser.add_argument("--selftest", type=Path, default=build / "r5f_selftest.appimage", help="the self-test that writes the flash")
    parser.add_argument("--sbl-ospi", type=Path, help="also write TI's OSPI bootloader at 0x0")
    parser.add_argument("--expect", default="Starting the scheduler", help="text that proves the image runs ('' for none)")
    parser.add_argument("--listen", type=float, default=20.0, help="seconds to show the console")
    args = parser.parse_args(argv)
    # The boot ROM and bootloaders print bytes that are not text: never fail on them.
    sys.stdout.reconfigure(errors="replace")

    for path in (args.image, args.sbl, args.selftest, args.sbl_ospi):
        if path is not None and not path.is_file():
            parser.error(f"{path} does not exist")

    started = time.monotonic()
    run_tool("uart_load.py", args.port, str(args.selftest), "--sbl", str(args.sbl), "--jtag-reset", "--listen", "20")

    with serial.Serial(args.port, 115200, timeout=0.2) as port:
        if args.sbl_ospi is not None:
            print(f"Writing {args.sbl_ospi.name} at 0x{SBL_OFFSET:x}")
            flash_write.write_flash(port, SBL_OFFSET, args.sbl_ospi.read_bytes())

        data = args.image.read_bytes()
        print(f"Writing {args.image.name} ({len(data)} bytes) at 0x{APP_OFFSET:x}")
        flash_write.write_flash(port, APP_OFFSET, data)
        print(f"Written and read back in {time.monotonic() - started:.0f} s; booting from flash")
        port.reset_input_buffer()
        port.write(b"\rb flash\r")
        port.flush()
        ok = uart_load.show_console(port, args.expect, args.listen)

    if args.expect and not ok:
        print(f"flash_boot: the image did not say {args.expect!r}", file=sys.stderr)
        return 1

    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except (subprocess.CalledProcessError, ValueError, serial.SerialException) as error:
        print(f"flash_boot: {error}", file=sys.stderr)
        sys.exit(1)
