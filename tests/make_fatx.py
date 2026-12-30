#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Formats an image file with FATX, using the reference library libfatx.

usage: make_fatx.py --hard-drive|--memory-unit <sectors per cluster> <image> [<file or folder/ to create> ...]

A hard drive gets a partition table with one partition. A file contains nothing but its own name."""
import sys

import pyfatx

from fatx_image import find_partition, open_image, write_partition_table

kind, sectors_per_cluster, image, items = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4:]
if kind == '--hard-drive':
    write_partition_table(image)

file_system = pyfatx.pyfatx_open_helper()
result = pyfatx.fatx_disk_format_partition(file_system, image.encode(), *find_partition(image), sectors_per_cluster)
if result != 0:
    sys.exit(result)

volume = open_image(image)
for item in items:
    if item.endswith("/"):
        volume.mkdir(item[:-1])
    else:
        volume.write(item, item.encode())
