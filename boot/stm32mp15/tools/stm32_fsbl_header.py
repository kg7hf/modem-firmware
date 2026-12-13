#!/usr/bin/env python3
# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

"""Wrap a raw binary in the STM32MP15 boot ROM image header (v1, 256 bytes).

The STM32MP15 boot ROM loads a first-stage boot loader (FSBL) from the boot
device into SYSRAM: the 256-byte header at 0x2FFC2400 and the payload right
after it at 0x2FFC2500, then jumps to the entry point.  This firmware is
linked to run there, so it can be the FSBL itself.

Header layout (all fields little-endian except the magic), as written by
TF-A tools/stm32image for header version 1:

  0x00  magic            'S' 'T' 'M' 0x32
  0x04  signature        64 bytes, unused (no signature check)
  0x44  checksum         byte sum of the payload, modulo 2^32
  0x48  header version   bytes 00 00 01 00 (version 1.0)
  0x4C  image length     payload size in bytes
  0x50  entry point
  0x54  reserved
  0x58  load address     address of the header itself
  0x5C  reserved
  0x60  image version
  0x64  option flags     bit 0 = 1: no signature verification
  0x68  ECDSA algorithm  1 (unused without a signature)
  0x6C  ECDSA public key 64 bytes, unused
  0xAC  padding          83 bytes
  0xFF  binary type      0
"""

import argparse
import struct
import sys

HEADER_SIZE = 0x100
MAGIC = b"STM2"
DEFAULT_LOAD_ADDRESS = 0x2FFC2400
# Payload limit: the SYSRAM from 0x2FFC2500 up to the 4 KB page that TF-A
# keeps back at the top (STM32MP_BINARY_SIZE in TF-A stm32mp1_def.h).
MAX_PAYLOAD = 0x3CB00


def read_elf_entry(elf_path):
    """Return e_entry from a 32-bit little-endian ELF file."""
    with open(elf_path, "rb") as elf:
        ident = elf.read(0x1C)
    if ident[:4] != b"\x7fELF" or ident[4] != 1 or ident[5] != 1:
        raise ValueError(f"{elf_path}: not a 32-bit little-endian ELF file")
    return struct.unpack_from("<I", ident, 0x18)[0]


def make_header(payload, load_address, entry_point, image_version):
    checksum = sum(payload) & 0xFFFFFFFF
    header = bytearray(HEADER_SIZE)
    header[0x00:0x04] = MAGIC
    struct.pack_into("<I", header, 0x44, checksum)
    header[0x48:0x4C] = bytes((0, 0, 1, 0))
    struct.pack_into("<IIIIIIII", header, 0x4C,
                     len(payload),       # image length
                     entry_point,
                     0,                  # reserved
                     load_address,
                     0,                  # reserved
                     image_version,
                     0x00000001,         # option flags: no signature
                     0x00000001)         # ECDSA algorithm
    header[0xFF] = 0                     # binary type
    return bytes(header)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("binary", help="raw image (objcopy -O binary)")
    parser.add_argument("output", help="image with the STM32 header (.stm32)")
    parser.add_argument("--elf", help="take the entry point from this ELF file")
    parser.add_argument("--entry", type=lambda s: int(s, 0),
                        help="entry point (default: from --elf, else load + 0x100)")
    parser.add_argument("--load", type=lambda s: int(s, 0), default=DEFAULT_LOAD_ADDRESS,
                        help="load address of the header (default 0x%(default)X)")
    parser.add_argument("--image-version", type=lambda s: int(s, 0), default=0)
    args = parser.parse_args()

    with open(args.binary, "rb") as f:
        payload = f.read()

    if args.entry is not None:
        entry = args.entry
    elif args.elf:
        entry = read_elf_entry(args.elf)
    else:
        entry = args.load + HEADER_SIZE

    payload_start = args.load + HEADER_SIZE
    if not payload_start <= entry < payload_start + len(payload):
        sys.exit(f"error: entry point 0x{entry:08X} is outside the payload "
                 f"(0x{payload_start:08X}-0x{payload_start + len(payload):08X}); "
                 f"is the image linked at 0x{payload_start:08X}?")
    if len(payload) > MAX_PAYLOAD:
        sys.exit(f"error: payload is {len(payload)} bytes, more than the "
                 f"{MAX_PAYLOAD} bytes of SYSRAM the boot ROM can load")

    with open(args.output, "wb") as f:
        f.write(make_header(payload, args.load, entry, args.image_version))
        f.write(payload)

    print(f"{args.output}: {len(payload)} byte payload, load 0x{args.load:08X}, "
          f"entry 0x{entry:08X}, checksum 0x{sum(payload) & 0xFFFFFFFF:08X}")


if __name__ == "__main__":
    main()
