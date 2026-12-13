# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

"""Warm-reset the SK-AM64's AM64x over the on-board XDS110 (J12).

The boot ROM then runs again; with the switches on UART boot it asks for an
image, so tools/uart_load.py can load the next one without a J8 power
cycle, even when the running image no longer answers.  Uses ST's OpenOCD
(STM32CubeIDE) and debug/sk_am64_xds110.cfg; set OPENOCD to use another.

    jtag_reset.py          warm reset
    jtag_reset.py --uart   warm reset into UART boot (after a flash boot)
    jtag_reset.py --id     print JTAGID and JTAG_USER_ID only
"""

from __future__ import annotations

import argparse
import glob
import os
import shutil
import subprocess
import sys
from pathlib import Path

CONFIG = Path(__file__).resolve().parents[1] / "debug" / "sk_am64_xds110.cfg"
ST_OPENOCD = "C:/ST/STM32CubeIDE_*/STM32CubeIDE/plugins/*externaltools.openocd*/tools/bin/openocd.exe"


def find_openocd() -> str:
    if os.environ.get("OPENOCD"):
        return os.environ["OPENOCD"]

    found = sorted(glob.glob(ST_OPENOCD))

    if found:
        return found[-1]

    path = shutil.which("openocd")

    if path:
        return path

    raise SystemExit("jtag_reset: OpenOCD not found (install STM32CubeIDE or set OPENOCD)")


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--id", action="store_true", help="read the chip ID registers only")
    parser.add_argument("--uart", action="store_true", help="boot from UART next (MAIN_DEVSTAT), whatever booted last")
    args = parser.parse_args(argv)

    action = "am64_id" if args.id else ("am64_uart_warm_reset" if args.uart else "am64_warm_reset")
    command = [find_openocd(), "-f", str(CONFIG), "-c", "init", "-c", "am64_connect", "-c", action, "-c", "shutdown"]
    result = subprocess.run(command, capture_output=True, text=True, check=False)
    output = result.stdout + result.stderr

    # The first scan reads all ones until TRST is released: not an error.
    if args.id:
        lines = [line for line in output.splitlines() if line.startswith("0x")]
        print("\n".join(lines) if lines else output)
        return 0 if lines else 1

    if "tap/device found" not in output:
        print(output, file=sys.stderr)
        print("jtag_reset: the chip did not answer on JTAG", file=sys.stderr)
        return 1

    print("Warm reset sent over JTAG")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
