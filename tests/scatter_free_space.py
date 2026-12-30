#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Marks clusters of an empty NTFS image as used, so that only single ones stay free.

usage: scatter_free_space.py <image> <distance between free clusters> [up to this cluster]"""
import sys

import numpy

from check_ntfs import CLUSTER_BITMAP, DATA, Volume, open_image


def main():
    image, distance = sys.argv[1], int(sys.argv[2])
    end = int(sys.argv[3]) if len(sys.argv) > 3 else None

    volume = Volume(open_image(image))
    bitmap = volume.parse_record(volume.raw_record(CLUSTER_BITMAP), CLUSTER_BITMAP).find(DATA)
    (first_cluster, _), = bitmap.runs
    with open(image, 'r+b') as file:
        file.seek(first_cluster * volume.cluster_bytes)
        is_used = numpy.unpackbits(numpy.frombuffer(file.read(bitmap.size), numpy.uint8), bitorder='little')

        marks = numpy.ones_like(is_used)
        marks[::distance] = 0
        is_used[:end] |= marks[:end]

        file.seek(first_cluster * volume.cluster_bytes)
        file.write(numpy.packbits(is_used, bitorder='little').tobytes())


main()
