#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes a file that looks like a program for the Xbox: it has a name and one section of random data.

usage: make_program.py <file> <name of the program> <size in bytes>"""
import os
import struct
import sys

path, title, size = sys.argv[1], sys.argv[2], int(sys.argv[3])

BASE = 0x10000
HEADER_BYTES = 0x400
CERTIFICATE, SECTION_TABLE, SECTION_NAME, DATA = 0x178, 0x348, 0x380, 0x1000

header = bytearray(DATA)
header[0:4] = b"XBEH"
struct.pack_into("<3I", header, 0x104, BASE, HEADER_BYTES, size)
struct.pack_into("<3I", header, 0x118, BASE + CERTIFICATE, 1, BASE + SECTION_TABLE)
struct.pack_into("<80s", header, CERTIFICATE + 12, title.encode("utf-16-le"))
struct.pack_into("<6I", header, SECTION_TABLE, 0, BASE + DATA, size - DATA, DATA, size - DATA, BASE + SECTION_NAME)
header[SECTION_NAME:SECTION_NAME + 5] = b".text"

with open(path, "wb") as file:
    file.write(header + os.urandom(size - DATA))
