# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

"""Copy a range of the SK-AM64's OSPI NOR flash to a file, through the self-test.

The self-test (selftest/selftest.cpp) must be running on the board: load it
with uart_load.py.  This sends "d OFFSET LENGTH" on the console port; the
self-test answers with a "DUMP" line, the raw bytes, and a "CRC32" line,
which this checks against the bytes it received.

    flash_dump.py COM11 0x0 0x40000 flash-0000000.bin

At 115200 baud a 256 KiB block takes about 23 s.  Needs pyserial.
"""

from __future__ import annotations

import argparse
import re
import sys
import time
import zlib
from pathlib import Path

import serial

SECONDS_PER_BYTE = 10.0 / 115200.0


def read_line(port: serial.Serial, deadline: float) -> bytes:
    line = bytearray()

    while time.monotonic() < deadline:
        byte = port.read(1)

        if not byte:
            continue

        line += byte

        if byte == b"\n":
            return bytes(line)

    raise TimeoutError("no answer from the self-test")


def dump(port: serial.Serial, offset: int, length: int) -> bytes:
    port.reset_input_buffer()
    port.write(f"\rd {offset:x} {length:x}\r".encode())
    deadline = time.monotonic() + 5.0

    while True:
        line = read_line(port, deadline)

        if b"ERROR" in line:
            raise ValueError(line.decode(errors="replace").strip())

        match = re.match(rb"DUMP ([0-9a-f]{8}) ([0-9a-f]{8})", line)

        if match:
            break

    if (int(match[1], 16), int(match[2], 16)) != (offset, length):
        raise ValueError("the self-test answered for another range")

    data = bytearray()
    deadline = time.monotonic() + 10.0 + length * SECONDS_PER_BYTE * 1.5
    port.timeout = 0.5

    while len(data) < length and time.monotonic() < deadline:
        data += port.read(min(65536, length - len(data)))

    if len(data) != length:
        raise TimeoutError(f"received {len(data)} of {length} bytes")

    deadline = time.monotonic() + 5.0
    trailer = b""

    while b"CRC32" not in trailer:
        trailer = read_line(port, deadline)

    sent = int(re.search(rb"CRC32 ([0-9a-f]{8})", trailer)[1], 16)
    received = zlib.crc32(data)

    if sent != received:
        raise ValueError(f"CRC mismatch: board 0x{sent:08x}, received 0x{received:08x}")

    return bytes(data)


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("port", help="J11's Standard port (MAIN_UART0), e.g. COM11")
    parser.add_argument("offset", type=lambda s: int(s, 0))
    parser.add_argument("length", type=lambda s: int(s, 0))
    parser.add_argument("output", type=Path)
    args = parser.parse_args(argv)

    try:
        with serial.Serial(args.port, 115200, timeout=0.5) as port:
            data = dump(port, args.offset, args.length)
    except (OSError, ValueError, TimeoutError, serial.SerialException) as error:
        print(f"flash_dump: {error}", file=sys.stderr)
        return 1

    args.output.write_bytes(data)
    print(f"{args.output}: {len(data)} bytes from flash 0x{args.offset:08x}, CRC32 0x{zlib.crc32(data):08x} checked")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
