#!/usr/bin/env python3
# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

"""Build the M4 image for the SD card's "m4" partition from the M4's two load
images.

    make_m4_image.py cm4.bin cm4_sram2.bin cm4.m4img

Stage 1 (boot/stm32mp15/fsbl) copies the partition, header included, to the
top of the DDR; core 0 checks it and starts the M4 from it.  A debug session
puts the same file there with gdb.  The layout is
platform/stm32mp15/include/m4_image.h; keep the two in step.

Header, 32 bytes, all fields little-endian:

  0x00  magic          "MFM4"
  0x04  version        1
  0x08  RETRAM bytes   the first part (cm4.bin)
  0x0C  SRAM2 bytes    the second part (cm4_sram2.bin), right after it
  0x10  image length   both parts
  0x14  image CRC      CRC-32 of both parts (zlib's crc32)
  0x18  reserved       0
  0x1C  header CRC     CRC-32 of bytes 0x00-0x1B

The output is padded to whole 512-byte blocks.
"""

import argparse
import struct
import sys
import zlib

MAGIC = b"MFM4"
VERSION = 1
BLOCK = 512
RETRAM_MAX = 0x10000          # m4_image.h, m4imgRETRAM_MAX
SRAM2_MAX = 0x20000           # m4imgSRAM2_MAX


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("retram", help="the RETRAM part (cm4.bin)")
    parser.add_argument("sram2", help="the SRAM2 part (cm4_sram2.bin)")
    parser.add_argument("output", help="the M4 image (.m4img)")
    args = parser.parse_args()

    with open(args.retram, "rb") as f:
        retram = f.read()
    with open(args.sram2, "rb") as f:
        sram2 = f.read()

    if not 0 < len(retram) <= RETRAM_MAX:
        sys.exit(f"error: RETRAM part is {len(retram)} bytes (1 to {RETRAM_MAX})")
    if len(sram2) > SRAM2_MAX:
        sys.exit(f"error: SRAM2 part is {len(sram2)} bytes (at most {SRAM2_MAX})")

    image = retram + sram2
    crc = zlib.crc32(image) & 0xFFFFFFFF
    fields = struct.pack("<4sIIIIII", MAGIC, VERSION, len(retram), len(sram2), len(image), crc, 0)
    blob = fields + struct.pack("<I", zlib.crc32(fields) & 0xFFFFFFFF) + image
    blob += bytes(-len(blob) % BLOCK)

    with open(args.output, "wb") as f:
        f.write(blob)

    print(f"{args.output}: {len(retram)} bytes RETRAM + {len(sram2)} SRAM2, CRC 0x{crc:08X}, "
          f"{len(blob) // BLOCK} blocks")


if __name__ == "__main__":
    main()
