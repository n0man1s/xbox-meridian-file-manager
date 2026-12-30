#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Gives a program for the Xbox what nxdk's cxbe has no options for: its version, and the image that dashboards show.

usage: finish_program.py <default.xbe> <version> <TitleImage.xbx>

The image becomes one more section at the end of the program. The Xbox does not load it when the program starts, because
only sections with the "preload" flag are loaded then. A program that already has a title image keeps it.
"""
import hashlib
import os
import struct
import sys
from pathlib import Path
from typing import NamedTuple

SECTION_NAME = b"$$XTIMAGE\0"
PAGE_BYTES = 0x1000

# Where the header of a program has these numbers. All addresses in it are places in memory, where the program starts at
# the base address with a copy of the header.
BASE_ADDRESS = 0x104
HEADER_BYTES = 0x108
MEMORY_BYTES = 0x10C
CERTIFICATE_ADDRESS = 0x118
SECTION_COUNT = 0x11C
SECTION_TABLE_ADDRESS = 0x120

VERSION_IN_CERTIFICATE = 0xAC


class Section(NamedTuple):
    flags: int
    address: int
    memory_bytes: int
    file_place: int
    file_bytes: int
    name_address: int
    use_count: int
    first_page_use_count_address: int
    last_page_use_count_address: int
    digest: bytes


SECTION_FORMAT = struct.Struct("<9I20s")

# Flags of a section
INSERTED_FILE = 0x08
FIRST_PAGE_READ_ONLY = 0x10
LAST_PAGE_READ_ONLY = 0x20


def round_up(value, unit):
    return (value + unit - 1) // unit * unit


def read_number(program, place):
    return struct.unpack_from("<I", program, place)[0]


def write_number(program, place, value):
    struct.pack_into("<I", program, place, value)


def set_version(program, version):
    certificate_place = read_number(program, CERTIFICATE_ADDRESS) - read_number(program, BASE_ADDRESS)
    write_number(program, certificate_place + VERSION_IN_CERTIFICATE, version)


def add_title_image(program, image):
    base = read_number(program, BASE_ADDRESS)
    count = read_number(program, SECTION_COUNT)
    table_place = read_number(program, SECTION_TABLE_ADDRESS) - base
    table = program[table_place:table_place + count * SECTION_FORMAT.size]
    sections = [Section(*fields) for fields in SECTION_FORMAT.iter_unpack(table)]
    if any(section.file_place + section.file_bytes > len(program) for section in sections):
        sys.exit("The end of the program is missing.")

    if any(program.startswith(SECTION_NAME, section.name_address - base) for section in sections):
        return

    # There is no room behind the table, so a longer one goes to the end of the header, with what the new section needs.
    new_table_place = round_up(read_number(program, HEADER_BYTES), 4)
    use_counts_place = new_table_place + len(table) + SECTION_FORMAT.size
    name_place = use_counts_place + 4
    header_end = name_place + len(SECTION_NAME)
    if header_end > min(min(section.address - base, section.file_place) for section in sections):
        sys.exit("The header of the program has no room for a title image.")

    memory_end = max(section.address + section.memory_bytes for section in sections)
    image_section = Section(
        flags=INSERTED_FILE | FIRST_PAGE_READ_ONLY | LAST_PAGE_READ_ONLY,
        address=round_up(memory_end, PAGE_BYTES),
        memory_bytes=len(image),
        file_place=round_up(len(program), PAGE_BYTES),
        file_bytes=len(image),
        name_address=base + name_place,
        use_count=0,
        first_page_use_count_address=base + use_counts_place,
        last_page_use_count_address=base + use_counts_place + 2,
        digest=hashlib.sha1(struct.pack("<I", len(image)) + image).digest())

    program[new_table_place:header_end] = table + SECTION_FORMAT.pack(*image_section) + bytes(4) + SECTION_NAME
    write_number(program, HEADER_BYTES, header_end)
    write_number(program, MEMORY_BYTES, image_section.address + image_section.memory_bytes - base)
    write_number(program, SECTION_COUNT, count + 1)
    write_number(program, SECTION_TABLE_ADDRESS, base + new_table_place)

    append_at_page(program, image)


def append_at_page(program, image):
    """Every section starts on a page of its own in the file, and nxdk's cxbe fills the last page, too."""
    program += bytes(round_up(len(program), PAGE_BYTES) - len(program))
    program += image
    program += bytes(round_up(len(program), PAGE_BYTES) - len(program))


def main():
    program_path, version, image_path = Path(sys.argv[1]), int(sys.argv[2]), Path(sys.argv[3])
    program = bytearray(program_path.read_bytes())
    if not program.startswith(b"XBEH"):
        sys.exit("This is not a program for the Xbox.")

    set_version(program, version)
    add_title_image(program, image_path.read_bytes())

    # Whoever interrupts this finds either the old or the new program, never a part of it.
    new_path = program_path.with_suffix(".new")
    new_path.write_bytes(program)
    os.replace(new_path, program_path)


if __name__ == "__main__":
    main()
