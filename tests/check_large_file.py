#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Checks a large file that size_test wrote, without using any code of the app.

usage: check_large_file.py < <file>
       check_large_file.py --fatx <image> <path>   reads it through libfatx"""
import sys

MEGABYTE = 1024 * 1024
ZEROS = bytes(MEGABYTE - 8)


def read_file():
    while block := sys.stdin.buffer.read(MEGABYTE):
        yield block


def read_from_fatx(image, path):
    import pyfatx
    from fatx_image import open_image

    volume = open_image(image)
    ffi, fs = pyfatx.ffi, volume.fs
    attributes = ffi.new('struct fatx_attr *')
    assert pyfatx.fatx_get_attr(fs, path.encode(), attributes) == 0

    buffer = ffi.new('char[]', MEGABYTE)
    for position in range(0, attributes.file_size, MEGABYTE):
        count = pyfatx.fatx_read(fs, path.encode(), position, min(MEGABYTE, attributes.file_size - position), buffer)
        assert count > 0
        yield bytes(ffi.buffer(buffer, count))


position = 0
for block in read_from_fatx(sys.argv[2], sys.argv[3]) if sys.argv[1:2] == ['--fatx'] else read_file():
    assert block[:8] == position.to_bytes(8, 'little')[:len(block)], position
    assert block[8:] == ZEROS[:max(len(block) - 8, 0)], position
    position += len(block)

print('checked', position, 'bytes')
