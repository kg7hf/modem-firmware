#!/usr/bin/env python3
# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

"""Send a new stage 2 or M4 image to the DK1's stage 1 over the console UART
(the ST-LINK virtual COM port), which writes it to the SD card's ssbl or m4
partition.  No debugger needed.

    python boot/stm32mp15/tools/fsbl_update.py CONSOLE_PORT build/dk1-debug/ca7_core0_ddr.stage2
    python boot/stm32mp15/tools/fsbl_update.py CONSOLE_PORT build/dk1-debug/cm4.m4img

Run it, then press the board's reset button (or it finds stage 1 already
waiting, when the card has no good stage 2).  The script calls stage 1
until it answers, sends the image block by block, prints the board's
report, and shows the console for a few seconds while the board boots with
it.  Close any terminal holding the port first.  Each run sends one image.

With --hold and no image it only calls stage 1 and leaves it waiting in
update mode, with the DDR up and nothing else running, so the debugger can
load an image into the DDR: stage 2 for a debug session
(board/stm32mp157d-dk1/debug/hold_stage1.ps1), or the on-board SD-card
writer (sdcard_writer_ddr).  See README.md.

    python boot/stm32mp15/tools/fsbl_update.py CONSOLE_PORT --hold

The protocol is in boot/stm32mp15/fsbl/fsbl_update.c; keep the two in step.  Needs
pyserial.
"""

import argparse
import struct
import sys
import time
import zlib

import serial

CALL = b"\x12"
ACK, NAK, CAN = 0x06, 0x15, 0x18
BLOCK = 512
MAGICS = {b"MFS2": "stage 2", b"MFM4": "M4 image"}   # stage2_image.h, m4_image.h
HEADER_SIZE = 32


def echo(data):
    """Show board text; the protocol's control bytes are not text."""
    text = bytes(b for b in data if b not in (ACK, NAK, CAN, 0x0D))
    sys.stdout.write(text.decode("ascii", "replace"))
    sys.stdout.flush()


def read_image(path):
    with open(path, "rb") as image:
        data = image.read()
    if len(data) < HEADER_SIZE or data[:4] not in MAGICS:
        sys.exit(f"{path}: not a stage-2 or M4 image (no MFS2 or MFM4 header)")
    if zlib.crc32(data[:28]) != struct.unpack_from("<I", data, 28)[0]:
        sys.exit(f"{path}: header CRC wrong")
    length = struct.unpack_from("<I", data, 16)[0]
    blocks = (HEADER_SIZE + length + BLOCK - 1) // BLOCK
    data = data.ljust(blocks * BLOCK, b"\0")[: blocks * BLOCK]
    return data, length, blocks


def call(port, seconds):
    """Send the call until stage 1 says it is ready."""
    seen = b""
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        # Back to back (64 bytes is 5.6 ms at 115200): stage 1 listens for
        # only 50 ms each boot.  Never block on the read.
        port.write(CALL * 64)
        data = port.read(port.in_waiting) if port.in_waiting else b""
        if data:
            echo(data)
            seen = (seen + data)[-256:]
            if b"Update  ready" in seen:
                return True
            if b"Update  no card" in seen:
                return False
    return False


def wait_answer(port, seconds):
    """The next control byte from the board, echoing text; None on timeout."""
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        data = port.read(1)
        if not data:
            continue
        if data[0] in (ACK, NAK, CAN):
            return data[0]
        echo(data)
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("port", help="console port, e.g. CONSOLE_PORT")
    parser.add_argument("image", nargs="?", help="stage-2 image (.stage2) or M4 image (.m4img)")
    parser.add_argument("--hold", action="store_true",
                        help="only call stage 1 and leave it waiting (no image)")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--wait", type=float, default=60.0,
                        help="seconds to wait for stage 1 to answer (default 60)")
    parser.add_argument("--show", type=float, default=8.0,
                        help="seconds of console to show after the update (default 8)")
    args = parser.parse_args()
    if args.hold == (args.image is not None):
        parser.error("give a stage-2 or M4 image, or --hold without one")

    if not args.hold:
        data, length, blocks = read_image(args.image)
        print(f"{args.image}: {MAGICS[data[:4]]}, {length} bytes, {blocks} blocks")

    with serial.Serial(args.port, args.baud, timeout=0.05) as port:
        print(f"Calling stage 1 on {args.port}: reset the board now.")
        if not call(port, args.wait):
            sys.exit("\nStage 1 did not answer (or has no card).")
        if args.hold:
            print("\nStage 1 is waiting in update mode: load the image now.")
            return
        time.sleep(0.5)   # stage 1 waits for quiet after the call
        echo(port.read(port.in_waiting))

        start = time.monotonic()
        index = 0
        tries = 0
        while index < blocks:
            body = struct.pack("<I", index) + data[index * BLOCK:(index + 1) * BLOCK]
            port.write(body + struct.pack("<I", zlib.crc32(body)))
            answer = wait_answer(port, 3.0)
            if answer == ACK:
                index += 1
                tries = 0
                if index % 32 == 0 or index == blocks:
                    sys.stdout.write(f"\r  sent {index}/{blocks} blocks")
                    sys.stdout.flush()
                continue
            if answer == CAN:
                time.sleep(0.2)
                echo(port.read(port.in_waiting))
                sys.exit("\nStage 1 refused the image.")
            tries += 1
            if tries > 10:
                sys.exit(f"\nBlock {index}: no ACK after 10 tries; giving up.")
            time.sleep(0.1)   # NAK or nothing: stage 1 resynchronises on quiet
        print(f"  ({time.monotonic() - start:.1f} s)")

        # The board's report, then the new stage 2 starting.
        seen = b""
        end = time.monotonic() + 60.0
        while time.monotonic() < end:
            got = port.read(port.in_waiting or 1)
            echo(got)
            seen = (seen + got)[-512:]
            if b"Update  done" in seen or b"card not written" in seen or b"Update  FAILED" in seen:
                break
        ok = b"Update  done" in seen
        end = time.monotonic() + args.show
        while time.monotonic() < end:
            echo(port.read(port.in_waiting or 1))
    print()
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
