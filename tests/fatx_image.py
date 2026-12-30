# SPDX-License-Identifier: GPL-3.0-or-later
"""FATX images through the reference library libfatx."""
import os
import struct

import pyfatx

# Hard drives have a partition table. The images need only one partition.
TABLE_MAGIC = b'****PARTINFO****'
FIRST_ENTRY_OFFSET = 48
ENTRY_BYTES = 32
ENTRY_IN_USE = 0x80000000
PARTITION_OFFSET = 512 * 1024


def write_table_entry(file, number, offset, size):
    """The offset and the size of the partition are in bytes."""
    file.seek(FIRST_ENTRY_OFFSET + number * ENTRY_BYTES)
    file.write(struct.pack('<16sIIII', b'DATA'.ljust(16), ENTRY_IN_USE, offset // 512, size // 512, 0))


def write_partition_table(image):
    with open(image, 'r+b') as file:
        file.write(TABLE_MAGIC)
        write_table_entry(file, 0, PARTITION_OFFSET, os.path.getsize(image) - PARTITION_OFFSET)


def find_partition(image):
    """Offset, size and sector size of the partition. An image without a table is a memory unit,
    whose superblock counts larger sectors."""
    size = os.path.getsize(image)

    with open(image, 'rb') as file:
        is_hard_drive = file.read(len(TABLE_MAGIC)) == TABLE_MAGIC

    return (PARTITION_OFFSET, size - PARTITION_OFFSET, 512) if is_hard_drive else (0, size, 4096)


def open_image(image):
    offset, size, sector_bytes = find_partition(image)
    return pyfatx.Fatx(image, offset, size, sector_size=sector_bytes)
