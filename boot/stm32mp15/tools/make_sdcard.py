#!/usr/bin/env python3
# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

"""Build the SD card layout the STM32MP15 boot ROM boots from.

The ROM reads a GPT-partitioned card and loads the first-stage boot loader
from the partition named "fsbl1" (or "fsbl2" if fsbl1 fails).  This writes:

  LBA 0         protective MBR
  LBA 1         primary GPT header
  LBA 2-33      primary partition entries
  LBA 34-545    fsbl1, 256 KiB: the .stm32 image
  LBA 546-1057  fsbl2, 256 KiB: the same image (the ROM's fallback copy)
  LBA 1058-17441  ssbl, 8 MiB, with --ssbl only: the stage-2 image that stage 1
                (boot/stm32mp15/fsbl) loads into DDR (boot/stm32mp15/tools/make_stage2.py)
  LBA 17442-19489 config, 1 MiB, with --ssbl only: the M4's saved settings
                (not written here, so a rewrite keeps them)
  LBA 19490-21537 m4, 1 MiB, with --ssbl only: the M4 image (--m4,
                boot/stm32mp15/tools/make_m4_image.py) that stage 1 hands
                to core 0
  LBA 32768-    data, to the last usable LBA, with --ssbl only: a Microsoft
                basic data partition for a FAT32 volume (the settings file,
                common/src/storage_sd.cpp). Not formatted here: the on-board
                card writer formats it, or format it FAT32 on a PC; until
                then the board keeps its settings in config.
  last 33 LBAs  backup partition entries and backup GPT header

The rest of the card is left unpartitioned.  This is the same layout as
TF-A's docs/plat/st/stm32mp1.rst, without the later partitions (TF-A's
next partition starts at LBA 1058 too).

Output modes:
  --image FILE                 a whole card image of --sectors sectors (default
                               4 MiB), for a disk imaging tool
  --head FILE --tail FILE      only the regions that have to be written, for
  [--m4-region FILE]           a card of exactly --sectors sectors (used by
                               write_sdcard.ps1, so the backup GPT ends up at
                               the real end of the card); the M4 image is a
                               region of its own, past config
"""

import argparse
import struct
import sys
import uuid
import zlib

SECTOR = 512
ENTRY_COUNT = 128
ENTRY_SIZE = 128
ENTRIES_SECTORS = ENTRY_COUNT * ENTRY_SIZE // SECTOR   # 32
FIRST_USABLE = 2 + ENTRIES_SECTORS                       # 34

# Partition type: Linux filesystem data, as ST's own SD card images use.
TYPE_LINUX_DATA = uuid.UUID("0FC63DAF-8483-4772-8E79-3D69D8477DE4")

FSBL_PARTITIONS = (("fsbl1", 34, 545), ("fsbl2", 546, 1057))
# Stage 2: boot/stm32mp15/fsbl/stage2_image.h, ssblFIRST_LBA and ssblPARTITION_LBAS.
SSBL_PARTITION = ("ssbl", 1058, 1058 + 16384 - 1)
# The M4's saved settings: stage2_image.h, settingsFIRST_LBA and settingsPARTITION_LBAS.
# Left as it is (not written), so the settings survive a rewrite.
CONFIG_PARTITION = ("config", 17442, 17442 + 2048 - 1)
# The M4 image: platform/stm32mp15/include/m4_image.h, m4imgFIRST_LBA and m4imgPARTITION_LBAS.
M4_PARTITION = ("m4", 19490, 19490 + 2048 - 1)
# The FAT32 volume: boot/stm32mp15/sdcard_writer/sdcard_writer.c, sdwDATA_FIRST.
DATA_FIRST = 32768
TYPE_BASIC_DATA = uuid.UUID("EBD0A0A2-B9E5-4433-87C0-68B6B72699C7")
FSBL_END = FSBL_PARTITIONS[-1][2] + 1                    # 1058


def layout(with_ssbl, total_sectors):
    """The partitions: with "data" to the last usable LBA when the card has
    room past DATA_FIRST (a whole card does; a small --image does not)."""
    if not with_ssbl:
        return FSBL_PARTITIONS
    partitions = FSBL_PARTITIONS + (SSBL_PARTITION, CONFIG_PARTITION, M4_PARTITION)
    last_usable = total_sectors - 1 - ENTRIES_SECTORS - 1
    if last_usable >= DATA_FIRST + 2048:
        partitions += (("data", DATA_FIRST, last_usable),)
    return partitions


def protective_mbr(total_sectors):
    mbr = bytearray(SECTOR)
    size = min(total_sectors - 1, 0xFFFFFFFF)
    # Status, CHS first (0/0/2), type 0xEE, CHS last (max), first LBA, sectors.
    mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\x00\x02\x00", 0xEE, b"\xFF\xFF\xFF", 1, size)
    mbr[510:512] = b"\x55\xAA"
    return bytes(mbr)


def partition_entries(disk_guid, partitions):
    entries = bytearray(ENTRY_COUNT * ENTRY_SIZE)
    for index, (name, first, last) in enumerate(partitions):
        unique = uuid.uuid5(disk_guid, name)
        kind = TYPE_BASIC_DATA if name == "data" else TYPE_LINUX_DATA
        struct.pack_into("<16s16sQQQ72s", entries, index * ENTRY_SIZE,
                         kind.bytes_le, unique.bytes_le, first, last, 0,
                         name.encode("utf-16-le"))
    return bytes(entries)


def gpt_header(total_sectors, disk_guid, entries, backup):
    last_lba = total_sectors - 1
    current, other = (last_lba, 1) if backup else (1, last_lba)
    entries_lba = last_lba - ENTRIES_SECTORS if backup else 2
    fields = [b"EFI PART", 0x00010000, 92, 0, 0,
              current, other, FIRST_USABLE, last_lba - ENTRIES_SECTORS - 1,
              disk_guid.bytes_le, entries_lba, ENTRY_COUNT, ENTRY_SIZE, zlib.crc32(entries)]
    layout = "<8sIIIIQQQQ16sQIII"
    header = struct.pack(layout, *fields)
    fields[3] = zlib.crc32(header)
    return struct.pack(layout, *fields).ljust(SECTOR, b"\x00")


def build(fsbl, ssbl, total_sectors, disk_guid):
    """The head (LBA 0 up to the end of what is written: the fsbl
    partitions, and the stage-2 image if given) and the tail (backup GPT).
    The M4 image, past config, is written as a region of its own."""
    partitions = layout(ssbl is not None, total_sectors)
    entries = partition_entries(disk_guid, partitions)

    head_sectors = FSBL_END + ((len(ssbl) + SECTOR - 1) // SECTOR if ssbl else 0)
    head = bytearray(head_sectors * SECTOR)
    head[0:SECTOR] = protective_mbr(total_sectors)
    head[SECTOR:2 * SECTOR] = gpt_header(total_sectors, disk_guid, entries, backup=False)
    head[2 * SECTOR:FIRST_USABLE * SECTOR] = entries
    for _, first, _ in FSBL_PARTITIONS:
        head[first * SECTOR:first * SECTOR + len(fsbl)] = fsbl
    if ssbl:
        first = SSBL_PARTITION[1]
        head[first * SECTOR:first * SECTOR + len(ssbl)] = ssbl

    tail = entries + gpt_header(total_sectors, disk_guid, entries, backup=True)
    return bytes(head), tail


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("fsbl", help="boot image with the STM32 header (.stm32)")
    parser.add_argument("--ssbl", help="stage-2 image with its header (make_stage2.py) for the ssbl partition")
    parser.add_argument("--m4", help="M4 image (make_m4_image.py) for the m4 partition; needs --ssbl")
    parser.add_argument("--sectors", type=int,
                        help="card size in 512-byte sectors (default 4 MiB, or 16 MiB with --ssbl)")
    parser.add_argument("--image", help="write a whole card image to this file")
    parser.add_argument("--head", help="write LBA 0 to the end of the images to this file")
    parser.add_argument("--tail", help="write the last 33 sectors to this file")
    parser.add_argument("--m4-region", help="with --m4: write the m4 partition's contents to this file")
    args = parser.parse_args()

    if not args.image and not (args.head and args.tail):
        parser.error("give --image, or both --head and --tail")
    if args.m4 and not args.ssbl:
        parser.error("--m4 needs --ssbl (the two-stage layout)")
    if args.m4 and args.head and not args.m4_region:
        parser.error("--m4 with --head needs --m4-region")
    partitions_end = (M4_PARTITION if args.ssbl else FSBL_PARTITIONS[-1])[2] + 1
    if args.sectors is None:
        args.sectors = 32768 if args.ssbl else 8192
    min_sectors = partitions_end + ENTRIES_SECTORS + 1
    if args.sectors < min_sectors:
        parser.error(f"--sectors must be at least {min_sectors}")

    with open(args.fsbl, "rb") as f:
        fsbl = f.read()
    if fsbl[:4] != b"STM2":
        sys.exit(f"error: {args.fsbl} has no STM32 header (run stm32_fsbl_header.py first)")
    partition_bytes = (FSBL_PARTITIONS[0][2] - FSBL_PARTITIONS[0][1] + 1) * SECTOR
    if len(fsbl) > partition_bytes:
        sys.exit(f"error: {args.fsbl} is {len(fsbl)} bytes; an fsbl partition holds {partition_bytes}")

    ssbl = None
    if args.ssbl:
        with open(args.ssbl, "rb") as f:
            ssbl = f.read()
        if ssbl[:4] != b"MFS2":
            sys.exit(f"error: {args.ssbl} has no stage-2 header (run make_stage2.py first)")
        ssbl_bytes = (SSBL_PARTITION[2] - SSBL_PARTITION[1] + 1) * SECTOR
        if len(ssbl) > ssbl_bytes:
            sys.exit(f"error: {args.ssbl} is {len(ssbl)} bytes; the ssbl partition holds {ssbl_bytes}")

    m4 = None
    if args.m4:
        with open(args.m4, "rb") as f:
            m4 = f.read()
        if m4[:4] != b"MFM4":
            sys.exit(f"error: {args.m4} has no M4 image header (run make_m4_image.py first)")
        m4_bytes = (M4_PARTITION[2] - M4_PARTITION[1] + 1) * SECTOR
        if len(m4) > m4_bytes:
            sys.exit(f"error: {args.m4} is {len(m4)} bytes; the m4 partition holds {m4_bytes}")
        m4 += bytes(-len(m4) % SECTOR)

    head, tail = build(fsbl, ssbl, args.sectors, uuid.uuid4())
    head_sectors = len(head) // SECTOR
    contents = (f"fsbl1 and fsbl2 = {args.fsbl}" + (f", ssbl = {args.ssbl}" if ssbl else "") +
                (f", m4 = {args.m4}" if m4 else ""))

    if args.image:
        card = bytearray(args.sectors * SECTOR)
        card[0:len(head)] = head
        if m4:
            first = M4_PARTITION[1] * SECTOR
            card[first:first + len(m4)] = m4
        card[len(card) - len(tail):] = tail
        with open(args.image, "wb") as f:
            f.write(card)
        print(f"{args.image}: {args.sectors} sectors, {contents}")
    if args.head and args.tail:
        with open(args.head, "wb") as f:
            f.write(head)
        with open(args.tail, "wb") as f:
            f.write(tail)
        if m4:
            with open(args.m4_region, "wb") as f:
                f.write(m4)
        print(f"{args.head}: LBA 0-{head_sectors - 1}; {args.tail}: LBA "
              f"{args.sectors - len(tail) // SECTOR}-{args.sectors - 1}" +
              (f"; {args.m4_region}: LBA {M4_PARTITION[1]}-{M4_PARTITION[1] + len(m4) // SECTOR - 1}" if m4 else "") +
              f"; {contents}")


if __name__ == "__main__":
    main()
