#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes a file on an NTFS image look like some that Windows leaves behind.

usage: mark_file.py <image> <name> encrypted   any file
       mark_file.py <image> <name> emptied     an empty file. Windows does not move its contents, of
                                               which there are none, back into the record."""
import struct
import sys

from check_ntfs import DATA, END_OF_ATTRIBUTES, FILE_NAME, STANDARD_INFORMATION, Volume, open_image, parse_file_name

FILE_IS_ENCRYPTED = ATTRIBUTE_IS_ENCRYPTED = 0x4000


def has_name(volume, number, name):
    names = [a.value for a in volume.parse_record(volume.raw_record(number), number).attributes if a.type == FILE_NAME]
    return any(parse_file_name(value).name == name for value in names)


def find_attribute(record, wanted):
    position, = struct.unpack_from('<H', record, 20)
    while True:
        type, length = struct.unpack_from('<II', record, position)
        if type == wanted:
            return position

        position += length


def mark_encrypted(record):
    information = find_attribute(record, STANDARD_INFORMATION)
    flags = information + struct.unpack_from('<H', record, information + 20)[0] + 32
    struct.pack_into('<I', record, flags, struct.unpack_from('<I', record, flags)[0] | FILE_IS_ENCRYPTED)
    struct.pack_into('<H', record, find_attribute(record, DATA) + 12, ATTRIBUTE_IS_ENCRYPTED)


def mark_emptied(record):
    """Replaces the contents, which come last, by contents outside of the record that have no clusters."""
    position = find_attribute(record, DATA)
    number, = struct.unpack_from('<H', record, position + 14)

    # type, length, is outside, name length and offset, flags, number, first and last cluster,
    # offset of the runs, compression unit, reserved, three sizes, no runs
    data = struct.pack('<IIBBHHHqqHHIqqq8x', DATA, 72, 1, 0, 64, 0, number, 0, -1, 64, 0, 0, 0, 0, 0)

    end = position + len(data) + 8
    assert end <= 510  # the last two bytes of every 512 protect the record against torn writes
    record[position:end] = data + struct.pack('<II', END_OF_ATTRIBUTES, 0)
    struct.pack_into('<I', record, 24, end)  # bytes in use


def main():
    image, name, kind = sys.argv[1:]
    volume = Volume(open_image(image))
    number = next(i for i in range(volume.mft_records) if volume.raw_record(i)[:4] == b'FILE' and has_name(volume, i, name))
    record = bytearray(volume.raw_record(number))
    {'encrypted': mark_encrypted, 'emptied': mark_emptied}[kind](record)

    with open(image, 'r+b') as file:
        file.seek(volume.record_position(number))
        file.write(record)


main()
