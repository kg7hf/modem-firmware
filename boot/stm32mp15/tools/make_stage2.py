#!/usr/bin/env python3
# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

"""Wrap a stage-2 image (linked for DDR) in the header stage 1 checks.

Stage 1 (boot/stm32mp15/fsbl) reads this from the start of the SD card's
"ssbl" partition, checks it, copies the image into DDR at its load address
and jumps to its entry point.  The layout is
boot/stm32mp15/fsbl/stage2_image.h; keep the two in step.

Header, 32 bytes, all fields little-endian:

  0x00  magic          "MFS2"
  0x04  version        1
  0x08  load address   where the image's first byte goes
  0x0C  entry point    where stage 1 jumps
  0x10  image length   bytes after the header
  0x14  image CRC      CRC-32 of the image (zlib's crc32)
  0x18  reserved       0
  0x1C  header CRC     CRC-32 of bytes 0x00-0x1B

The output is padded to whole 512-byte blocks.
"""

import argparse
import struct
import sys
import zlib

MAGIC = b"MFS2"
VERSION = 1
HEADER_SIZE = 32
BLOCK = 512
DDR_BASE = 0xC0000000
DDR_SIZE = 0x20000000
PARTITION_BYTES = 16384 * BLOCK   # ssbl partition, 8 MiB (stage2_image.h)


def read_elf(elf_path):
    """Return (e_entry, lowest load address with file contents) of a
    32-bit little-endian ELF file."""
    with open(elf_path, "rb") as elf:
        data = elf.read()
    if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        raise ValueError(f"{elf_path}: not a 32-bit little-endian ELF file")
    entry, phoff = struct.unpack_from("<II", data, 0x18)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x2A)
    loads = []
    for i in range(phnum):
        p_type, _, _, p_paddr, p_filesz = struct.unpack_from("<IIIII", data, phoff + i * phentsize)
        if p_type == 1 and p_filesz > 0:   # PT_LOAD with bytes in the file
            loads.append(p_paddr)
    if not loads:
        raise ValueError(f"{elf_path}: no loadable segment")
    return entry, min(loads)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("binary", help="raw image (objcopy -O binary)")
    parser.add_argument("output", help="image with the stage-2 header")
    parser.add_argument("--elf", required=True, help="the ELF the binary was made from (entry, load address)")
    args = parser.parse_args()

    with open(args.binary, "rb") as f:
        image = f.read()
    entry, load = read_elf(args.elf)

    if not (DDR_BASE <= load and load + len(image) <= DDR_BASE + DDR_SIZE):
        sys.exit(f"error: image 0x{load:08X}+{len(image)} is not inside the DDR "
                 f"(0x{DDR_BASE:08X}-0x{DDR_BASE + DDR_SIZE:08X}); link it for DDR")
    if not load <= entry < load + len(image):
        sys.exit(f"error: entry point 0x{entry:08X} is outside the image")
    if HEADER_SIZE + len(image) > PARTITION_BYTES:
        sys.exit(f"error: {HEADER_SIZE + len(image)} bytes do not fit the {PARTITION_BYTES}-byte ssbl partition")

    fields = struct.pack("<4sIIIIII", MAGIC, VERSION, load, entry, len(image),
                         zlib.crc32(image) & 0xFFFFFFFF, 0)
    header = fields + struct.pack("<I", zlib.crc32(fields) & 0xFFFFFFFF)
    blob = header + image
    blob += bytes(-len(blob) % BLOCK)

    with open(args.output, "wb") as f:
        f.write(blob)

    print(f"{args.output}: {len(image)} byte image, load 0x{load:08X}, entry 0x{entry:08X}, "
          f"CRC 0x{zlib.crc32(image) & 0xFFFFFFFF:08X}, {len(blob) // BLOCK} blocks")


if __name__ == "__main__":
    main()
