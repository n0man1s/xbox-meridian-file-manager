#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Checks the consistency of a FATX image, as chkdsk does with other file systems. There is no such tool for FATX.

usage: check_fatx.py <image>

Follows the clusters of every file and folder, starting with the root folder. Each cluster that the table calls taken
has to belong to exactly one of them, and each file needs as many as its size says. Shares no code with the app."""
import struct
import sys

import numpy

from fatx_image import find_partition

SUPERBLOCK_BYTES = TABLE_PAGE_BYTES = 4096
MIN_WIDE_TABLE_ENTRIES = 0xFFF0
FREE = 0

ENTRY = struct.Struct('<BB42sII12x')  # length of the name, attributes, name, first cluster, size, dates
DELETED, ENDS = 0xE5, (0x00, 0xFF)
IS_FOLDER = 0x10

problems = []


class Partition:
    def __init__(self, image):
        start, size, sector_bytes = find_partition(image)
        with open(image, 'rb') as file:
            file.seek(start)
            self.data = file.read(size)

        magic, _, sectors_per_cluster, self.root = struct.unpack_from('<4sIII', self.data)
        assert magic == b'FATX'
        self.cluster_bytes = sectors_per_cluster * sector_bytes

        entry_count = size // self.cluster_bytes + 1
        self.is_wide = entry_count >= MIN_WIDE_TABLE_ENTRIES
        self.table = numpy.frombuffer(self.data, '<u4' if self.is_wide else '<u2', entry_count, SUPERBLOCK_BYTES)

        table_pages = -(-self.table.nbytes // TABLE_PAGE_BYTES)
        self.first_cluster_offset = SUPERBLOCK_BYTES + table_pages * TABLE_PAGE_BYTES
        self.cluster_count = (size - self.first_cluster_offset) // self.cluster_bytes

        self.owners = {}  # of the clusters that have been visited

    def is_last(self, link):
        return link >= (0xFFFFFFF8 if self.is_wide else 0xFFF8)

    def chain(self, first, owner):
        """The clusters of a file or folder."""
        clusters = []
        cluster = first
        while True:
            if not 1 <= cluster <= self.cluster_count:
                problems.append(f'{owner}: cluster {cluster} does not exist')
                break

            if cluster in self.owners:
                problems.append(f'{owner}: shares cluster {cluster} with {self.owners[cluster]}')
                break

            self.owners[cluster] = owner
            clusters.append(cluster)
            cluster = int(self.table[cluster])
            if self.is_last(cluster):
                break

        return clusters

    def contents(self, clusters):
        starts = [self.first_cluster_offset + (cluster - 1) * self.cluster_bytes for cluster in clusters]
        return b''.join(self.data[start:start + self.cluster_bytes] for start in starts)


def check_folder(partition, first_cluster, path):
    """Returns the number of items in the folder and below."""
    names = set()
    count = 0
    for entry in ENTRY.iter_unpack(partition.contents(partition.chain(first_cluster, path or '/'))):
        length, attributes, name, cluster, size = entry
        if length in ENDS:
            break

        if length == DELETED:
            continue

        item = f'{path}/{name[:length].decode("cp1252")}'
        if length > len(name) or item.lower() in names:
            problems.append(f'{item}: the name is damaged or not the only one')

        names.add(item.lower())
        count += 1
        if attributes & IS_FOLDER:
            count += check_folder(partition, cluster, item)
            continue

        clusters = partition.chain(cluster, item) if size or cluster else []
        if len(clusters) != -(-size // partition.cluster_bytes):
            problems.append(f'{item}: {size} bytes in {len(clusters)} clusters')

    return count


def main():
    partition = Partition(sys.argv[1])
    count = check_folder(partition, partition.root, '')

    taken = numpy.flatnonzero(partition.table[1:partition.cluster_count + 1] != FREE) + 1
    lost = [int(cluster) for cluster in taken if int(cluster) not in partition.owners]
    if lost:
        problems.append(f'{len(lost)} clusters are taken but belong to nothing, such as {lost[0]}')

    print(f'{count} files and folders, {len(problems)} problems')
    print('\n'.join(problems[:20]))
    sys.exit(bool(problems))


if __name__ == '__main__':
    main()
