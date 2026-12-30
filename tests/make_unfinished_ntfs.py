#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Puts a clean NTFS image into a state in which Windows leaves drives.

usage: make_unfinished_ntfs.py <image> <state>

marked    the volume is marked for a check, as after a crash
resized   the journal has to be made larger or smaller
checked   a check of the volume was interrupted
journal   Windows has the volume open, as when a drive is pulled out
journal2  the same with the journal format of Windows 8 and later
mirror    the copy of the first records is out of date, as when a drive is
          pulled out between two writes"""
import struct
import sys

from check_ntfs import DATA, LOG_FILE, VOLUME, VOLUME_INFORMATION, VOLUME_IS_DIRTY, Volume, open_image

NOBODY = 0xFFFF
VOLUME_FLAGS = {'marked': VOLUME_IS_DIRTY, 'resized': 0x0002, 'checked': 0x4000}


def protect(block):
    """Adds the marks that reveal torn writes. The opposite of apply_fixups in check_ntfs.py."""
    offset, count = struct.unpack_from('<HH', block, 4)
    mark = struct.pack('<H', 1)
    block[offset:offset + 2] = mark

    for i in range(1, count):
        end = i * 512
        block[offset + 2 * i:offset + 2 * i + 2] = block[end - 2:end]
        block[end - 2:end] = mark

    return block


def restart_page(file_size, major_version, minor_version):
    """The start of a journal with one user, who has not signed off."""
    page = bytearray(4096)
    struct.pack_into('<4sHHQIIHhh', page, 0, b'RSTR', 0x1E, 9, 0, 4096, 4096, 0x30, minor_version, major_version)
    sequence_bits = 67 - file_size.bit_length()
    struct.pack_into('<QHHHHIHHQIHH', page, 0x30, 0x100000, 1, NOBODY, 0, 0, sequence_bits, 0xE0, 0x40, file_size, 0, 0x30, 0x40)
    struct.pack_into('<QQHHH6xI8s', page, 0x70, 0, 0, NOBODY, NOBODY, 0, 8, 'NTFS'.encode('utf-16le'))
    return protect(page)


def main():
    image, state = sys.argv[1:]
    volume = Volume(open_image(image))
    changes = {}  # position to data
    record_position = volume.record_position(VOLUME)
    if state in VOLUME_FLAGS:
        record = bytearray(volume.raw_record(VOLUME))
        flags = record.index(volume.parse_record(record, VOLUME).find(VOLUME_INFORMATION).value) + 10
        struct.pack_into('<H', record, flags, VOLUME_FLAGS[state])
        changes[record_position] = record
        changes[volume.mirror_cluster * volume.cluster_bytes + VOLUME * volume.record_bytes] = record
    elif state in ('journal', 'journal2'):
        volume.records[LOG_FILE] = volume.parse_record(volume.raw_record(LOG_FILE), LOG_FILE)
        log = volume.stream(LOG_FILE, DATA)
        page = restart_page(log.size, *((2, 0) if state == 'journal2' else (1, 1)))
        start = log.runs[0][0] * volume.cluster_bytes
        changes = {start: page, start + 4096: page}
    elif state == 'mirror':
        changes[record_position + 8] = struct.pack('<Q', 1)  # when the record was last changed
    else:
        sys.exit(__doc__)

    with open(image, 'r+b') as file:
        for position, data in changes.items():
            file.seek(position)
            file.write(data)


main()
