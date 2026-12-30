#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns an empty folder of a mounted NTFS volume into a junction, as mklink /J does on Windows.

usage: make_junction.py <folder> <target>"""
import os
import struct
import sys

IS_MOUNT_POINT = 0xA0000003

folder, target = sys.argv[1:]
real_name = f'\\??\\{target}'.encode('utf-16le')
shown_name = target.encode('utf-16le')
data = struct.pack('<HHHH', 0, len(real_name), len(real_name) + 2, len(shown_name)) + real_name + b'\0\0' + shown_name + b'\0\0'
os.setxattr(folder, 'system.ntfs_reparse_data', struct.pack('<IHH', IS_MOUNT_POINT, len(data), 0) + data)
