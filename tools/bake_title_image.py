#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns the icon into icon/TitleImage.xbx, the picture that finish_program.py puts into the program.

usage: bake_title_image.py <default.tbn> <TitleImage.xbx>

Needs Pillow. The result is an XPR0 file, the kind of texture that the games have in their title images: a header
of 2 KB, followed by the pixels.
"""
import struct
import sys
from pathlib import Path

from PIL import Image

SIZE_BITS = 7
SIZE = 1 << SIZE_BITS  # the usual width and height of a title image

HEADER_BYTES = 0x800
PADDING = b"\xAD"

# Two-dimensional, without a border, 32 bits per pixel with alpha, one level, and the size as powers of two.
TEXTURE_FORMAT = 0x29 | 0x06 << 8 | 1 << 16 | SIZE_BITS << 20 | SIZE_BITS << 24
TEXTURE_WITH_ONE_USER = 4 << 16 | 1  # the kind of resource, and how many use it
END_OF_HEADER = 0xFFFFFFFF


def middle_square(picture):
    """The icon is a poster. Its symbol is in the middle, and title images are square."""
    top = (picture.height - picture.width) // 2
    return picture.crop((0, top, picture.width, top + picture.width))


def spread_bits(value):
    """Moves bit i to bit 2 * i."""
    return sum((value >> i & 1) << 2 * i for i in range(SIZE_BITS))


def pixels_in_texture_order(picture):
    """The graphics chip expects "swizzled" pixels: in the position of a pixel, the bits of x and y alternate."""
    rows = picture.tobytes("raw", "BGRA")  # blue comes first
    pixels = bytearray(len(rows))
    for y in range(SIZE):
        for x in range(SIZE):
            source = 4 * (y * SIZE + x)
            target = 4 * (spread_bits(x) | spread_bits(y) << 1)
            pixels[target:target + 4] = rows[source:source + 4]

    return bytes(pixels)


def main():
    icon, output = sys.argv[1:]
    picture = middle_square(Image.open(icon)).convert("RGBA").resize((SIZE, SIZE), Image.Resampling.LANCZOS)
    pixels = pixels_in_texture_order(picture)

    # The zeros: the pixels come right behind the header, the texture is not locked, and it needs no width of a row.
    texture = struct.pack("<5I", TEXTURE_WITH_ONE_USER, 0, 0, TEXTURE_FORMAT, 0)
    header = struct.pack("<4s2I", b"XPR0", HEADER_BYTES + len(pixels), HEADER_BYTES) + texture
    header += struct.pack("<I", END_OF_HEADER)
    Path(output).write_bytes(header.ljust(HEADER_BYTES, PADDING) + pixels)


if __name__ == "__main__":
    main()
