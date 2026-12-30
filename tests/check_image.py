#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Reads back what volume_test left on an image, without using any code of the app.

usage: check_image.py <folder>        a mounted or extracted file system
       check_image.py --fatx <image>  a FATX image, read through libfatx"""
import mmap
import os
import struct
import sys

# Status codes of libfatx.
SUCCESS, DELETED_ENTRY, END_OF_FOLDER = 0, 1, 2


def pattern(size, seed):
    """Same generator as makePattern() in volume_test.cpp."""
    state = (seed * 2654435761 + 1) & 0xFFFFFFFF
    data = bytearray(size)
    for i in range(size):
        state = (state * 1664525 + 1013904223) & 0xFFFFFFFF
        data[i] = state >> 24

    return bytes(data)


class Folder:
    def __init__(self, root):
        self.root = root

    def names(self, path):
        return set(os.listdir(self.root + path))

    def read(self, path):
        with open(self.root + path, 'rb') as file:
            return file.read()


class FatxImage:
    def __init__(self, image):
        from fatx_image import open_image
        self.fs = open_image(image)

        with open(image, 'rb') as file:
            self.bytes = mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ)

    def names(self, path):
        # The library's own listdir() stops at the first deleted entry and only accepts ASCII.
        import pyfatx
        ffi, fs = pyfatx.ffi, self.fs.fs
        folder = ffi.new('struct fatx_dir *')
        assert pyfatx.fatx_open_dir(fs, path.encode(), folder) == SUCCESS

        entry, attributes = ffi.new('struct fatx_dirent *'), ffi.new('struct fatx_attr *')
        next_entry = ffi.new('struct fatx_dirent **')
        names = set()
        while (status := pyfatx.fatx_read_dir(fs, folder, entry, attributes, next_entry)) != END_OF_FOLDER:
            assert status in (SUCCESS, DELETED_ENTRY), status

            if status == SUCCESS:
                names.add(ffi.string(attributes.filename).decode('cp1252'))

            if pyfatx.fatx_next_dir_entry(fs, folder) != SUCCESS:
                break

        pyfatx.fatx_close_dir(fs, folder)
        return names

    def read(self, path):
        return bytes(self.fs.read(path))

    def modified(self, name):
        """Time and date as stored on the disk. The library takes the time of creation for this one."""
        entry = self.bytes.find(bytes([len(name), 0]) + name.encode().ljust(42, b'\xff'))
        assert entry >= 0, name
        return struct.unpack_from('<HH', self.bytes, entry + 56)


def main():
    source = FatxImage(sys.argv[2]) if sys.argv[1] == '--fatx' else Folder(sys.argv[1])

    assert source.names('/') == {'sizes', 'names', 'rename', 'moved folder', 'hidden.sys', 'many'}, source.names('/')
    assert source.names('/rename') == {'other.bin'}, source.names('/rename')

    for size in (0, 1, 511, 512, 513, 4095, 4096, 4097, 16383, 16384, 16385, 65536, 131072, 131073):
        assert source.read(f'/sizes/{size}.bin') == pattern(size, size), size

    if isinstance(source, FatxImage):
        # 21:34:56 on 2005-11-22, the date that volume_test gives to all files.
        assert source.modified('512.bin') == (21 << 11 | 34 << 5 | 56 // 2, (2005 - 2000) << 9 | 11 << 5 | 22)

    assert source.read('/moved folder/moved.bin') == pattern(70000, 3)
    assert {'plain.txt', 'Two Words.TXT', '.hidden', 'Ünïcödé é.txt'} <= source.names('/names')

    many = source.names('/many')
    assert len(many) == 525

    for i in range(1, 700, 50):
        assert source.read(f'/many/entry number {i}.txt') == pattern(i, i)


main()
