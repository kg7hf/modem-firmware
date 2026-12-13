# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

"""Pack ELF images into a TI AM64x application image (the "appimage").

TI's bootloaders (the UART, OSPI and SD SBLs of the MCU+ SDK) load an
application image: a multicore header naming each file's core, then one
RPRC file per core.  The bootloader copies every RPRC section to its
address, then starts the cores.  This writes the same layout as TI's
elf2rprc.js and multicoreImageGen.js, without Node.js or the SDK:

    multicore header  "MSTR", file count, device ID, 0
                      per file: core ID, offset of its RPRC from the start
                      0, "MEND"
    RPRC file         "RPRC", entry, 0, section count, version 1
                      per section: address, 0, size, 0, 0, then the data

(SDK source/drivers/bootloader/bootloader_priv.h: Bootloader_MetaHeader*,
Bootloader_Rprc*.)  A section is each ELF program header of type PT_LOAD
with bytes in the file (NOLOAD regions such as .bss and the stacks have
none; the image's start-up zeroes them), at its physical address, padded
to a multiple of 8 bytes.

Usage:
    make_appimage.py OUT.appimage ELF@CORE [ELF@CORE ...]

CORE is a core name (r5f0_0, r5f0_1, r5f1_0, r5f1_1, a53_0, a53_1, m4f) or
a number.  The file is the image the loaders send (tools/uart_load.py).
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

DEVICE_ID_AM64X = 55

# The SDK's BOOTIMAGE_CORE_ID_<core> for the AM64x.
CORE_IDS = {
    "a53_0": 0,
    "a53_1": 1,
    "r5f0_0": 4,
    "r5f0_1": 5,
    "r5f1_0": 6,
    "r5f1_1": 7,
    "m4f": 14,
}

PT_LOAD = 1
SECTION_ALIGN = 8


class ImageError(Exception):
    """The ELF file cannot be packed."""


def load_segments(elf: bytes) -> tuple[int, list[tuple[int, bytes]]]:
    """Return the entry point and the (address, data) of each loadable segment."""
    if elf[:4] != b"\x7fELF":
        raise ImageError("not an ELF file")

    if elf[5] != 1:
        raise ImageError("not a little-endian ELF file")

    if elf[4] == 1:     # ELF32: the R5F and the M4F
        entry, phoff = struct.unpack_from("<II", elf, 24)
        phentsize, phnum = struct.unpack_from("<HH", elf, 42)
    elif elf[4] == 2:   # ELF64: the A53
        entry, phoff = struct.unpack_from("<QQ", elf, 24)
        phentsize, phnum = struct.unpack_from("<HH", elf, 54)
    else:
        raise ImageError("unknown ELF class")

    segments = []

    for index in range(phnum):
        offset = phoff + index * phentsize

        if elf[4] == 1:
            p_type, p_offset, _vaddr, p_paddr, p_filesz = struct.unpack_from("<5I", elf, offset)
        else:
            p_type, _flags, p_offset, _vaddr, p_paddr, p_filesz = struct.unpack_from("<2I4Q", elf, offset)

        if p_paddr > 0xFFFF_FFFF or entry > 0xFFFF_FFFF:
            raise ImageError("address above 4 GiB: RPRC holds 32-bit addresses")

        if p_type != PT_LOAD or p_filesz == 0:
            continue

        data = elf[p_offset:p_offset + p_filesz]
        data += bytes(-len(data) % SECTION_ALIGN)
        segments.append((p_paddr, data))

    if not segments:
        raise ImageError("no loadable segments")

    return entry, segments


def rprc(entry: int, segments: list[tuple[int, bytes]]) -> bytes:
    out = bytearray(struct.pack("<4s4I", b"RPRC", entry, 0, len(segments), 1))

    for address, data in segments:
        out += struct.pack("<5I", address, 0, len(data), 0, 0)
        out += data

    return bytes(out)


def appimage(files: list[tuple[int, bytes]]) -> bytes:
    header_size = 16 + 8 * len(files) + 8
    header = bytearray(struct.pack("<4s3I", b"MSTR", len(files), DEVICE_ID_AM64X, 0))
    body = bytearray()

    for core_id, file in files:
        header += struct.pack("<2I", core_id, header_size + len(body))
        body += file

    header += struct.pack("<I4s", 0, b"MEND")
    return bytes(header + body)


def core_id(name: str) -> int:
    if name in CORE_IDS:
        return CORE_IDS[name]

    try:
        return int(name, 0)
    except ValueError:
        raise ImageError(f"unknown core '{name}' ({', '.join(CORE_IDS)})") from None


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("output", type=Path)
    parser.add_argument("inputs", nargs="+", metavar="ELF@CORE")
    args = parser.parse_args(argv)

    try:
        files = []

        for item in args.inputs:
            path, _, core = item.rpartition("@")

            if not path:
                raise ImageError(f"'{item}': expected ELF@CORE")

            entry, segments = load_segments(Path(path).read_bytes())
            files.append((core_id(core), rprc(entry, segments)))
            summary = ", ".join(f"0x{address:08x} {len(data)} B" for address, data in segments)
            print(f"{Path(path).name} -> core {core}: {summary}")

        image = appimage(files)
    except (ImageError, OSError) as error:
        print(f"make_appimage: {error}", file=sys.stderr)
        return 1

    args.output.write_bytes(image)
    print(f"{args.output.name}: {len(image)} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
