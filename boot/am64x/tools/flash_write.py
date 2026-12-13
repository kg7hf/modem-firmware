# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

"""Write a file into the SK-AM64's OSPI NOR flash, through the self-test.

The self-test (selftest/selftest.cpp) must be running: load it with
uart_load.py.  This sends "w OFFSET LENGTH CRC32"; the self-test answers
"SEND", takes the bytes into DDR, checks their CRC-32, erases the 256 KiB
blocks they cover, programs them and reads them back.

    flash_write.py COM11 0x0 sbl_ospi.gp.tiimage
    flash_write.py COM11 0x80000 build/sk-debug/r5f_selftest.appimage

OFFSET must be 256 KiB-aligned: everything else in those blocks is erased.
The last block (0x3FC0000) holds the OSPI PHY-tuning pattern TI's OSPI
bootloader reads; a write that reaches it is refused without
--tuning-block.  At 115200 baud the transfer takes about 90 s per MiB.
Needs pyserial.
"""

from __future__ import annotations

import argparse
import sys
import time
import zlib
from pathlib import Path

import serial

BLOCK = 256 * 1024
FLASH_BYTES = 64 * 1024 * 1024
TUNING_BLOCK = FLASH_BYTES - BLOCK   # TI's OSPI PHY-tuning pattern
SECONDS_PER_BYTE = 10.0 / 115200.0


def read_until(port: serial.Serial, markers: tuple[bytes, ...], timeout: float) -> bytes:
    deadline = time.monotonic() + timeout
    text = bytearray()

    while time.monotonic() < deadline:
        chunk = port.read(port.in_waiting or 1)

        if chunk:
            sys.stdout.write(chunk.decode("ascii", "replace"))
            sys.stdout.flush()
            text += chunk

            if any(marker in text for marker in markers):
                return bytes(text)

    raise TimeoutError("no answer from the self-test")


def write_flash(port: serial.Serial, offset: int, data: bytes) -> None:
    crc = zlib.crc32(data)
    port.reset_input_buffer()
    port.write(f"\rw {offset:x} {len(data):x} {crc:x}\r".encode())
    answer = read_until(port, (b"SEND\r\n", b"ERROR"), 5.0)

    if b"ERROR" in answer:
        raise ValueError("the self-test refused the write")

    port.write(data)
    port.flush()
    blocks = (len(data) + BLOCK - 1) // BLOCK
    # Erase (up to a few seconds a block), program, read back.
    timeout = 30.0 + len(data) * SECONDS_PER_BYTE + blocks * 5.0 + len(data) / 20_000.0
    answer = read_until(port, (b"ok\r\n",), timeout)

    if b"ERROR" in answer or b"Write" not in answer:
        raise ValueError("the write failed")

    if f"CRC32 0x{crc:08x} read back".encode() not in answer:
        raise ValueError("the read-back CRC does not match the file")


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("port", help="J11's Standard port (MAIN_UART0), e.g. COM11")
    parser.add_argument("offset", type=lambda s: int(s, 0))
    parser.add_argument("file", type=Path)
    parser.add_argument("--tuning-block", action="store_true", help="allow erasing the last block (0x3FC0000)")
    args = parser.parse_args(argv)

    if args.offset % BLOCK != 0:
        parser.error("OFFSET must be 256 KiB-aligned")

    try:
        data = args.file.read_bytes()
        end = args.offset + (len(data) + BLOCK - 1) // BLOCK * BLOCK

        if end > FLASH_BYTES:
            parser.error("the file does not fit")

        if end > TUNING_BLOCK and not args.tuning_block:
            parser.error("this write would erase the PHY-tuning block at 0x3FC0000 (use --tuning-block to allow it)")

        print(f"Writing {args.file.name}, {len(data)} bytes, at 0x{args.offset:08x} "
              f"(erases 0x{args.offset:08x} - 0x{end:08x})", flush=True)

        with serial.Serial(args.port, 115200, timeout=0.5, write_timeout=60) as port:
            write_flash(port, args.offset, data)
    except (OSError, ValueError, TimeoutError, serial.SerialException) as error:
        print(f"\nflash_write: {error}", file=sys.stderr)
        return 1

    print(f"\n{args.file.name} is in flash at 0x{args.offset:08x}, read back and checked")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
