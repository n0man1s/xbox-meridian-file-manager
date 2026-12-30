#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Gives an Xbox hard drive that has a single partition more of the same.

usage: repeat_xbox_partition.py <image> <count>"""
import sys

from fatx_image import find_partition, write_table_entry

image, count = sys.argv[1], int(sys.argv[2])
offset, size, _ = find_partition(image)

with open(image, 'r+b') as file:
    file.seek(offset)
    partition = file.read(size)
    for i in range(count):
        write_table_entry(file, i, offset + i * size, size)
        file.seek(offset + i * size)
        file.write(partition)
