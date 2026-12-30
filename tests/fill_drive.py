#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fills a freshly formatted image until only its last part is free.

usage: fill_drive.py <image> <bytes to leave free>

Whatever is written afterwards lands at the very end of the drive, which is how
the tests reach the last clusters of a 2 TB drive within seconds. Only the
allocation tables and the root folder are written. The contents of the filling
are holes in the image. Knows FAT16, FAT32, exFAT and FATX on a drive with sectors of 512 bytes."""
import struct
import sys

import numpy

from fatx_image import TABLE_MAGIC, find_partition

SECTOR = 512
LARGEST_FAT_FILE = 0xFFFFFFFF


class Image:
    def __init__(self, name):
        self.file = open(name, 'r+b')
        self.name = name

    def read(self, offset, size):
        self.file.seek(offset)
        return self.file.read(size)

    def write(self, offset, data):
        self.file.seek(offset)
        self.file.write(data)


def split_into_files(first, last, clusters_per_file):
    """Yields (first cluster, cluster count) of files that cover first..last."""
    while first <= last:
        count = min(clusters_per_file, last - first + 1)
        yield first, count
        first += count


def write_chains(image, table_offset, entry_type, files, end_marker):
    """Writes the table entries of files whose clusters are consecutive."""
    width = numpy.dtype(entry_type).itemsize
    for first, count in files:
        entries = numpy.arange(first + 1, first + count + 1, dtype=entry_type)
        entries[-1] = end_marker
        image.write(table_offset + first * width, entries.tobytes())


def fill_fat(image, bytes_to_leave):
    boot = image.read(0, SECTOR)
    sectors_per_cluster, reserved_sectors, table_count = struct.unpack_from('<BHB', boot, 13)
    root_entries, sector_count = struct.unpack_from('<HH', boot, 17)
    table_sectors = struct.unpack_from('<H', boot, 22)[0]
    sector_count = sector_count or struct.unpack_from('<I', boot, 32)[0]

    is_fat32 = table_sectors == 0
    if is_fat32:
        table_sectors = struct.unpack_from('<I', boot, 36)[0]

    root_sector = reserved_sectors + table_count * table_sectors
    data_sector = root_sector + root_entries * 32 // SECTOR
    cluster_bytes = sectors_per_cluster * SECTOR
    last_cluster = (sector_count - data_sector) // sectors_per_cluster + 1

    first_free = 3 if is_fat32 else 2  # cluster 2 is the root folder of FAT32
    last_used = last_cluster - bytes_to_leave // cluster_bytes
    files = list(split_into_files(first_free, last_used, LARGEST_FAT_FILE // cluster_bytes))
    for table in range(table_count):
        table_offset = (reserved_sectors + table * table_sectors) * SECTOR
        write_chains(image, table_offset, '<u4' if is_fat32 else '<u2', files, 0x0FFFFFFF if is_fat32 else 0xFFFF)

    root = b''.join(struct.pack('<11sB8xHHHHI', b'FILL%04dBIN' % i, 0x20, first >> 16, 0, 0x5921, first & 0xFFFF,
                                count * cluster_bytes) for i, (first, count) in enumerate(files))
    root_offset = root_sector * SECTOR
    assert len(root) <= (cluster_bytes if is_fat32 else root_entries * 32), 'the root folder is too small'
    assert not any(image.read(root_offset, 32)), 'the volume must be empty and have no label'
    image.write(root_offset, root)

    if is_fat32:
        image.write(SECTOR + 488, struct.pack('<II', last_cluster - last_used, last_used + 1))


def exfat_checksum(data, skipped=()):
    checksum = 0
    for i, byte in enumerate(data):
        if i not in skipped:
            checksum = ((checksum << 15 | checksum >> 1) + byte) & 0xFFFF

    return checksum


def fill_exfat(image, bytes_to_leave):
    boot = image.read(0, SECTOR)
    heap_sector, cluster_count, root_cluster = struct.unpack_from('<III', boot, 88)
    cluster_bytes = 1 << (boot[108] + boot[109])

    def offset_of(cluster):
        return heap_sector * SECTOR + (cluster - 2) * cluster_bytes

    root = image.read(offset_of(root_cluster), cluster_bytes)
    used_bytes = next(i for i in range(0, cluster_bytes, 32) if root[i] == 0)
    bitmap_entry = next(root[i:i + 32] for i in range(0, used_bytes, 32) if root[i] == 0x81)
    bitmap_offset = offset_of(struct.unpack_from('<I', bitmap_entry, 20)[0])

    bitmap = numpy.frombuffer(image.read(bitmap_offset, (cluster_count + 7) // 8), dtype=numpy.uint8)
    bits = numpy.unpackbits(bitmap, bitorder='little')

    first = int(numpy.flatnonzero(bits)[-1]) + 1
    end = cluster_count - bytes_to_leave // cluster_bytes
    assert not bits[first:].any() and first < end

    bits[first:end] = 1
    image.write(bitmap_offset, numpy.packbits(bits, bitorder='little').tobytes())

    name = 'FILL.BIN'
    size = (end - first) * cluster_bytes
    in_one_piece = 0x03
    name_hash = exfat_checksum(name.encode('utf-16le'))
    stamp = 0x59210000

    entries = bytearray(struct.pack('<BBHHHIII12x', 0x85, 2, 0, 0x20, 0, stamp, stamp, stamp)
                        + struct.pack('<BBBBHHQIIQ', 0xC0, in_one_piece, 0, len(name), name_hash, 0, size, 0, first + 2, size)
                        + struct.pack('<BB30s', 0xC1, 0, name.encode('utf-16le')))
    struct.pack_into('<H', entries, 2, exfat_checksum(entries, skipped=(2, 3)))
    image.write(offset_of(root_cluster) + used_bytes, entries)


def fill_fatx(image, bytes_to_leave):
    start, size, sector_bytes = find_partition(image.name)
    sectors_per_cluster, root_cluster = struct.unpack_from('<II', image.read(start, 16), 8)
    cluster_bytes = sectors_per_cluster * sector_bytes

    has_wide_entries = size // cluster_bytes >= 0xFFF0
    entry_bytes = 4 if has_wide_entries else 2
    table_bytes = ((size // cluster_bytes + 1) * entry_bytes + 4095) // 4096 * 4096

    data_offset = 4096 + table_bytes  # from the start of the partition
    last_cluster = (size - data_offset) // cluster_bytes

    last_used = last_cluster - bytes_to_leave // cluster_bytes
    files = list(split_into_files(root_cluster + 1, last_used, LARGEST_FAT_FILE // cluster_bytes))
    write_chains(image, start + 4096, '<u4' if has_wide_entries else '<u2', files, 0xFFFFFFFF if has_wide_entries else 0xFFFF)

    root = b''.join(struct.pack('<BB42sII12x', 12, 0, (b'FILL%04d.BIN' % i).ljust(42, b'\xff'), first, count * cluster_bytes)
                    for i, (first, count) in enumerate(files))
    assert len(root) < cluster_bytes, 'the root folder is too small'
    image.write(start + data_offset + (root_cluster - 1) * cluster_bytes, root)


def main():
    image = Image(sys.argv[1])
    bytes_to_leave = int(sys.argv[2])
    boot = image.read(0, SECTOR)
    if boot.startswith((b'FATX', TABLE_MAGIC)):
        fill_fatx(image, bytes_to_leave)
    elif boot[3:11] == b'EXFAT   ':
        fill_exfat(image, bytes_to_leave)
    else:
        fill_fat(image, bytes_to_leave)


main()
