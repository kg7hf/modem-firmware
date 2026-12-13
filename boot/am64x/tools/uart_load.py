# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

"""Load an application image into the AM64x over the boot ROM's UART boot.

With the boot switches on UART boot (README.md), the boot ROM asks for its
first image on MAIN_UART0 (J11's Standard port, 115200 8N1) by sending 'C'
every few seconds: XMODEM-1k with CRC.  This tool:

  1. optionally asks a running self-test to warm-reset first (--reset), or
     warm-resets the chip over JTAG (--jtag-reset, tools/jtag_reset.py), so
     the ROM asks again without a power cycle;
  2. waits for the ROM's requests;
  3. sends TI's UART bootloader (stage 1: system firmware, LPDDR4, core
     clocks), then the application image (tools/make_appimage.py) the
     bootloader asks for next;
  4. receives the bootloader's reply (4 bytes, 0x53554343 = loaded and
     started);
  5. prints the console until the image says --expect (default "selftest
     ready") or --listen seconds pass.

The bootloader image is TI's SK UART SBL packaged with the GP system
firmware (sbl_uart.gp.tiimage; README.md says how it is built).  Give it with
--sbl or the AM64X_SBL_UART environment variable.

Needs pyserial.  Exit status 0 when the expected text arrived.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import time
from pathlib import Path

import serial

SOH, STX, EOT, ACK, NAK, CAN = 0x01, 0x02, 0x04, 0x06, 0x15, 0x18
CRC_REQUEST = ord("C")
BLOCK = 1024
RETRIES = 10
SBL_LOADED = (0x53554343).to_bytes(4, "little")   # the SBL's "loaded" status


class LoadError(Exception):
    """The transfer failed."""


def crc16(data: bytes) -> int:
    """CRC-16/XMODEM (polynomial 0x1021, initial 0)."""
    crc = 0

    for byte in data:
        crc ^= byte << 8

        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if crc & 0x8000 else (crc << 1)
            crc &= 0xFFFF

    return crc


def read_byte(port: serial.Serial, timeout: float) -> int | None:
    port.timeout = timeout
    data = port.read(1)
    return data[0] if data else None


def wait_for_request(port: serial.Serial, timeout: float) -> None:
    """Wait for the receiver's 'C' (start of a CRC-mode transfer)."""
    deadline = time.monotonic() + timeout

    while time.monotonic() < deadline:
        if read_byte(port, 0.5) == CRC_REQUEST:
            return

    raise LoadError("no transfer request from the target")


def send_file(port: serial.Serial, data: bytes, name: str) -> None:
    """Send one file with XMODEM-1k; the receiver has asked with 'C'."""
    blocks = [data[i:i + BLOCK] for i in range(0, len(data), BLOCK)]

    for number, block in enumerate(blocks, start=1):
        block = block.ljust(BLOCK, b"\x1a")
        crc = crc16(block)
        packet = bytes([STX, number & 0xFF, 0xFF - (number & 0xFF)]) + block + bytes([crc >> 8, crc & 0xFF])

        for _ in range(RETRIES):
            port.reset_input_buffer()
            port.write(packet)
            reply = read_byte(port, 5.0)

            if reply == ACK:
                break

            if reply == CAN:
                raise LoadError(f"{name}: the target cancelled at block {number}")
        else:
            raise LoadError(f"{name}: block {number} not acknowledged")

    for _ in range(RETRIES):
        port.write(bytes([EOT]))

        if read_byte(port, 5.0) == ACK:
            print(f"Sent {name}, {len(data)} bytes", flush=True)
            return

    raise LoadError(f"{name}: end of transfer not acknowledged")


def receive_reply(port: serial.Serial, timeout: float) -> bytes:
    """Receive the bootloader's reply file (XMODEM, CRC mode)."""
    deadline = time.monotonic() + timeout
    received = bytearray()

    while time.monotonic() < deadline:
        port.write(bytes([CRC_REQUEST]))
        start = read_byte(port, 1.0)

        while start in (SOH, STX):
            size = 128 if start == SOH else BLOCK
            port.timeout = 5.0
            rest = port.read(2 + size + 2)

            if len(rest) != 2 + size + 2 or rest[0] != 0xFF - rest[1]:
                raise LoadError("garbled reply from the bootloader")

            payload = rest[2:2 + size]

            if crc16(payload) != (rest[-2] << 8 | rest[-1]):
                port.write(bytes([NAK]))
            else:
                received += payload
                port.write(bytes([ACK]))

            start = read_byte(port, 5.0)

            if start == EOT:
                port.write(bytes([ACK]))
                return bytes(received)

    raise LoadError("no reply from the bootloader")


def open_port(name: str) -> serial.Serial:
    return serial.Serial(name, 115200, timeout=0.5, write_timeout=5)


def wait_for_rom(name: str, timeout: float) -> serial.Serial:
    """Wait for three 'C' in a row, the ROM asking for its first image, and
    return the open port.  The port may vanish meanwhile: a power cycle
    with the USB cables pulled takes the CP2105 off USB, so keep reopening
    it until it is back."""
    print(f"Waiting up to {timeout:.0f} s for the boot ROM on {name} "
          "(power-cycle J8, or use --reset / --jtag-reset)", flush=True)
    deadline = time.monotonic() + timeout
    port: serial.Serial | None = None
    run = 0

    while time.monotonic() < deadline:
        try:
            if port is None:
                port = open_port(name)
                run = 0

            byte = read_byte(port, 0.5)
        except (serial.SerialException, OSError):
            if port is not None:
                port.close()
                port = None
                print(f"{name} went away; waiting for it to come back", flush=True)

            time.sleep(0.5)
            continue

        if byte is None:
            continue

        run = run + 1 if byte == CRC_REQUEST else 0

        if run == 3:
            print("Boot ROM is asking for an image", flush=True)
            return port

    if port is not None:
        port.close()

    raise LoadError("the boot ROM did not ask for an image (check J8 power, the boot switches and the port)")


def show_console(port: serial.Serial, expect: str, listen: float) -> bool:
    deadline = time.monotonic() + listen
    text = bytearray()
    port.timeout = 0.2

    while time.monotonic() < deadline:
        chunk = port.read(port.in_waiting or 1)

        if not chunk:
            continue

        sys.stdout.write(chunk.decode("ascii", "replace"))
        sys.stdout.flush()
        text += chunk

        if expect and expect.encode() in text:
            return True

    return not expect


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("port", help="J11's Standard port (MAIN_UART0), e.g. COM11")
    parser.add_argument("image", type=Path, help="the application image (.appimage)")
    parser.add_argument("--sbl", type=Path, default=os.environ.get("AM64X_SBL_UART"),
                        help="TI's UART bootloader image (default: $AM64X_SBL_UART)")
    parser.add_argument("--reset", action="store_true", help="send the reset command to a running self-test first")
    parser.add_argument("--jtag-reset", action="store_true", help="warm-reset the chip over the XDS110 first")
    parser.add_argument("--wait", type=float, default=60.0, help="seconds to wait for the boot ROM")
    parser.add_argument("--expect", default="selftest ready", help="text that proves the image runs ('' for none)")
    parser.add_argument("--listen", type=float, default=15.0, help="seconds to show the console")
    args = parser.parse_args(argv)

    if args.sbl is None:
        parser.error("give the UART bootloader with --sbl or AM64X_SBL_UART")

    try:
        sbl = args.sbl.read_bytes()
        image = args.image.read_bytes()

        if image[:4] != b"MSTR":
            raise LoadError(f"{args.image.name} is not an application image")

        if args.reset:
            with open_port(args.port) as port:
                port.write(b"\rr\r")    # end any partial line, then the reset command

        if args.jtag_reset:
            # --uart: after a flash boot, MAIN_DEVSTAT still says flash.
            subprocess.run([sys.executable, str(Path(__file__).with_name("jtag_reset.py")), "--uart"], check=True)

        with wait_for_rom(args.port, args.wait) as port:
            send_file(port, sbl, args.sbl.name)
            wait_for_request(port, 30.0)
            send_file(port, image, args.image.name)
            status = receive_reply(port, 20.0)[:4]

            if status != SBL_LOADED:
                raise LoadError(f"the bootloader reported {status.hex()}, not loaded")

            print("Bootloader: image loaded and started", flush=True)

            if not show_console(port, args.expect, args.listen):
                raise LoadError(f"the image did not say '{args.expect}' within {args.listen:.0f} s")
    except (LoadError, OSError, serial.SerialException, subprocess.CalledProcessError) as error:
        print(f"\nuart_load: {error}", file=sys.stderr)
        return 1

    print()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
