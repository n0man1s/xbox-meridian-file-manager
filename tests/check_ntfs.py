#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Checks the consistency of an NTFS image, as chkdsk does on Windows.

usage: check_ntfs.py <image>
       check_ntfs.py --every-step <image> <log>

Shares no code with the app or with NTFS-3G. Every record, cluster and folder
entry is looked at twice, from the side of the file and from the side of the
table that keeps count of it, and both have to agree.

The second form is about pulling out a drive. It repeats the writes that
ntfs_test has logged and checks the image after each of them. An unfinished
change may leave problems behind if the volume is marked, so that Windows
repairs it, but no two files may ever share a cluster, and files with names
that start with "kept" must never change."""
import collections
import functools
import mmap
import struct
import sys

import numpy

RECORD_IN_USE, RECORD_IS_FOLDER = 1, 2
STANDARD_INFORMATION, ATTRIBUTE_LIST, FILE_NAME, OBJECT_ID, VOLUME_INFORMATION = 0x10, 0x20, 0x30, 0x40, 0x70
DATA, INDEX_ROOT, INDEX_ALLOCATION, BITMAP, REPARSE_POINT = 0x80, 0x90, 0xA0, 0xB0, 0xC0
END_OF_ATTRIBUTES = 0xFFFFFFFF
MFT, MFT_MIRROR, LOG_FILE, VOLUME, CLUSTER_BITMAP, BAD_CLUSTERS, UPCASE = 0, 1, 2, 3, 6, 8, 10
FIRST_USER_RECORD = 24
VOLUME_IS_DIRTY = 1
ENTRY_HAS_CHILD, ENTRY_IS_LAST = 1, 2
ENTRY_IS_FOLDER = 0x10000000
COPIED_FLAGS = 0x27  # read-only, hidden, system, archive
DOS_NAME = 2

Attribute = collections.namedtuple('Attribute', 'type name is_resident value runs first_vcn allocated size initialized')
FileName = collections.namedtuple('FileName', 'parent allocated size flags namespace name')

IS_MARKED = 'the volume is marked as dirty'
MIRROR_IS_OUTDATED = 'the copy of the first records is out of date'
SHARES_CLUSTERS = 'shares clusters'

problems = []


def report(text):
    problems.append(text)


def record_number(reference):
    return reference & 0xFFFFFFFFFFFF


def has_bit(bitmap, number):
    return bool(bitmap[number // 8] >> number % 8 & 1)


def lists_damaged_clusters(number, attribute):
    """This stream is as large as the volume, but all clusters that are in order are holes."""
    return number == BAD_CLUSTERS and attribute.name == '$Bad'


class Unreadable(Exception):
    """A record or index node of which not all has been written."""


def apply_fixups(block, signature):
    """Undoes the marks that reveal whether all of a block has been written, 512 bytes at a time."""
    if block[:4] != signature:
        raise Unreadable('no signature')

    block = bytearray(block)
    offset, count = struct.unpack_from('<HH', block, 4)
    marks = block[offset:offset + 2 * count]
    for i in range(1, count):
        end = i * 512
        if block[end - 2:end] != marks[:2]:
            raise Unreadable('torn write')

        block[end - 2:end] = marks[2 * i:2 * i + 2]

    return bytes(block)


def decode_runs(data):
    """Yields (first cluster or None for a hole, cluster count)."""
    position, cluster = 0, 0
    while data[position]:
        length_bytes, offset_bytes = data[position] & 15, data[position] >> 4
        position += 1

        count = int.from_bytes(data[position:position + length_bytes], 'little', signed=True)
        position += length_bytes

        delta = int.from_bytes(data[position:position + offset_bytes], 'little', signed=True)
        position += offset_bytes

        cluster += delta
        yield (cluster if offset_bytes else None), count


def parse_file_name(value):
    parent, allocated, size, flags = struct.unpack_from('<Q32xQQI', value)
    length, namespace = value[64], value[65]
    return FileName(parent, allocated, size, flags, namespace, value[66:66 + 2 * length].decode('utf-16le', 'surrogatepass'))


class Volume:
    def __init__(self, data):
        self.data = data
        boot = data[:512]
        assert boot[3:11] == b'NTFS    ', 'not an NTFS image'

        sector, per_cluster = struct.unpack_from('<HB', boot, 11)
        if per_cluster > 128:
            per_cluster = 1 << (256 - per_cluster)  # large clusters are stored as a negative power of two

        self.cluster_bytes = sector * per_cluster
        self.cluster_count = struct.unpack_from('<Q', boot, 40)[0] // per_cluster
        mft_cluster, self.mirror_cluster, record_size, _, _, _, index_size = struct.unpack_from('<QQbBBBb', boot, 48)
        self.record_bytes = record_size * self.cluster_bytes if record_size > 0 else 1 << -record_size
        self.index_bytes = index_size * self.cluster_bytes if index_size > 0 else 1 << -index_size

        first = self.parse_record(self.read_clusters(mft_cluster, 0, self.record_bytes), MFT)
        self.records = {MFT: first}

        # The description of a very fragmented table is spread over further records, which it contains itself.
        self.mft_runs = first.find(DATA).runs
        self.load_record_group(MFT)
        self.mft_runs = self.stream(MFT, DATA).runs
        self.mft_records = self.stream(MFT, DATA).size // self.record_bytes

    def read_clusters(self, cluster, skip, size):
        start = cluster * self.cluster_bytes + skip
        return self.data[start:start + size]

    def read_runs(self, runs, offset, size):
        result = bytearray()
        position = 0
        for cluster, count in runs:
            length = count * self.cluster_bytes
            skip = offset + len(result) - position
            if skip < length:
                take = min(length - skip, size - len(result))
                result += bytes(take) if cluster is None else self.read_clusters(cluster, skip, take)
                if len(result) == size:
                    break

            position += length

        return bytes(result)

    def raw_record(self, number):
        return self.read_runs(self.mft_runs, number * self.record_bytes, self.record_bytes)

    def record_position(self, number):
        """Where a record is on the image, for the scripts that change one."""
        first_cluster, count = self.mft_runs[0]
        assert number * self.record_bytes < count * self.cluster_bytes
        return first_cluster * self.cluster_bytes + number * self.record_bytes

    def parse_record(self, block, number):
        return Record(apply_fixups(block, b'FILE'), number)

    def load_record_group(self, number):
        """Joins a base record with the records that its attribute list names."""
        record = self.records[number]
        attribute_list = record.find(ATTRIBUTE_LIST)
        if not attribute_list:
            return

        data = self.contents(attribute_list)
        position = 0
        others = []
        while position < len(data):
            length, = struct.unpack_from('<H', data, position + 4)
            if length == 0:
                report(f'record {number}: the list of its attributes has not been written completely')
                break

            other = record_number(struct.unpack_from('<Q', data, position + 16)[0])
            if other != number and other not in others:
                others.append(other)

            position += length

        for other in others:
            try:
                extension = self.parse_record(self.raw_record(other), other)
            except Unreadable as error:
                report(f'record {number}: extension record {other} has {error}')
                continue

            if not extension.is_in_use or record_number(extension.base) != number:
                report(f'record {number}: extension record {other} does not belong to it')

            record.attributes += extension.attributes
            record.extensions.append(other)

    def contents(self, attribute):
        if attribute.is_resident:
            return attribute.value

        data = self.read_runs(attribute.runs, 0, attribute.size)
        return data[:attribute.initialized].ljust(attribute.size, b'\0')

    def stream(self, number, type, name=''):
        """One attribute, joined from all its parts."""
        parts = sorted((a for a in self.records[number].attributes if a.type == type and a.name == name), key=lambda a: a.first_vcn)
        if not parts:
            return None

        runs = []
        for part in parts:
            if not part.is_resident:
                if sum(count for _, count in runs) != part.first_vcn:
                    report(f'record {number}: attribute {type:#x} has a gap at {part.first_vcn}')

                runs += part.runs

        return parts[0]._replace(runs=runs)

    def check(self):
        self.check_volume_state()
        self.load_all_records()
        self.check_mirror()
        self.check_clusters()
        self.check_names()
        self.check_lists()

    def check_volume_state(self):
        self.records[VOLUME] = self.parse_record(self.raw_record(VOLUME), VOLUME)
        flags, = struct.unpack_from('<H', self.records[VOLUME].find(VOLUME_INFORMATION).value, 10)
        if flags & VOLUME_IS_DIRTY:
            report(IS_MARKED)

    def load_all_records(self):
        in_use = self.contents(self.stream(MFT, BITMAP))
        parsed = {}
        for number in range(self.mft_records):
            block = self.raw_record(number)
            is_marked = has_bit(in_use, number)
            try:
                record = self.parse_record(block, number)
            except Unreadable as error:
                if is_marked:
                    report(f'record {number}: {error}')

                continue

            if record.is_in_use != is_marked:
                report(f'record {number}: in use {record.is_in_use}, marked {is_marked}')

            if record.is_in_use:
                parsed[number] = record

        self.records = {number: record for number, record in parsed.items() if record.base == 0}
        for number in list(self.records):
            self.load_record_group(number)

        claimed = {other for record in self.records.values() for other in record.extensions}
        for number in parsed.keys() - self.records.keys() - claimed:
            report(f'record {number}: extension that no file uses')

    def check_mirror(self):
        size = max(4 * self.record_bytes, self.cluster_bytes)
        size = min(size, self.stream(MFT_MIRROR, DATA).size)
        if self.read_runs(self.mft_runs, 0, size) != self.read_clusters(self.mirror_cluster, 0, size):
            report(MIRROR_IS_OUTDATED)

    def check_clusters(self):
        """Every cluster belongs to one file at most, and the bitmap knows about it."""
        used = numpy.zeros((self.cluster_count + 7) // 8 * 8, dtype=numpy.bool_)
        for number, record in self.records.items():
            for attribute in record.attributes:
                if attribute.is_resident or lists_damaged_clusters(number, attribute):
                    continue

                for cluster, count in attribute.runs:
                    if cluster is None:
                        continue

                    if cluster < 0 or cluster + count > self.cluster_count:
                        report(f'record {number}: clusters outside of the volume')
                        continue

                    if used[cluster:cluster + count].any():
                        report(f'record {number}: {SHARES_CLUSTERS} {cluster}+{count} with another file')

                    used[cluster:cluster + count] = True

            self.check_sizes(number, record)

        used[self.cluster_count:] = True  # the bits behind the last cluster are always set
        expected = numpy.packbits(used, bitorder='little')
        bitmap = numpy.frombuffer(self.contents(self.stream(CLUSTER_BITMAP, DATA)), dtype=numpy.uint8)[:len(expected)]

        unused = int(numpy.bitwise_count(bitmap & ~expected).sum())
        unmarked = int(numpy.bitwise_count(expected & ~bitmap).sum())
        if unused or unmarked:
            first = int(numpy.flatnonzero(bitmap != expected)[0]) * 8
            report(f'{unused} clusters are marked but unused, {unmarked} are used but unmarked, from cluster {first} on')

    def check_sizes(self, number, record):
        for attribute in record.attributes:
            if attribute.is_resident or attribute.first_vcn != 0 or lists_damaged_clusters(number, attribute):
                continue

            stream = self.stream(number, attribute.type, attribute.name)

            if not attribute.initialized <= attribute.size <= attribute.allocated:
                report(f'record {number}: initialized {attribute.initialized}, size {attribute.size}, allocated {attribute.allocated}')

            clusters = sum(count for _, count in stream.runs)
            if clusters * self.cluster_bytes != attribute.allocated:
                report(f'record {number}: attribute {attribute.type:#x} has {clusters} clusters for {attribute.allocated} bytes')

    # ---- Names ---------------------------------------------------------------

    def check_names(self):
        """Every name of a file is listed in exactly the folder that the file names, and the other way around."""
        table = struct.unpack('<65536H', self.contents(self.stream(UPCASE, DATA)))

        def sort_key(name):
            encoded = name.encode('utf-16le', 'surrogatepass')
            units = struct.unpack(f'<{len(encoded) // 2}H', encoded)
            return [table[unit] for unit in units], units

        expected = {}
        for number, record in self.records.items():
            names = [parse_file_name(a.value) for a in record.attributes if a.type == FILE_NAME]
            if len(names) != record.link_count:
                report(f'record {number}: {len(names)} names but a link count of {record.link_count}')

            if not names and number >= FIRST_USER_RECORD:
                report(f'record {number}: no name')

            for name in names:
                expected[record_number(name.parent), name.name, name.namespace] = (number, record)
                parent = self.records.get(record_number(name.parent))
                if not parent or parent.sequence != name.parent >> 48:
                    report(f'record {number}: "{name.name}" is in a folder that does not exist')

        for folder, record in self.records.items():
            if not record.is_folder or not self.stream(folder, INDEX_ROOT, '$I30'):
                continue

            entries = [(struct.unpack_from('<Q', entry)[0], parse_file_name(key)) for entry, key in self.index_entries(folder, '$I30')]
            for (_, first), (_, second) in zip(entries, entries[1:]):
                if sort_key(first.name) >= sort_key(second.name):
                    report(f'folder {folder}: "{second.name}" is out of order')

            for reference, name in entries:
                number, target = expected.pop((folder, name.name, name.namespace), (None, None))
                if number != record_number(reference) or target.sequence != reference >> 48:
                    report(f'folder {folder}: "{name.name}" leads to record {record_number(reference)}, which has no such name')
                    continue

                self.check_entry(folder, name, number, target)

        for (folder, name, _), (number, _) in expected.items():
            report(f'record {number}: "{name}" is missing in folder {folder}')

    def check_entry(self, folder, name, number, target):
        """Folder entries repeat the size, the space and the flags of a file."""
        if bool(name.flags & ENTRY_IS_FOLDER) != target.is_folder:
            report(f'folder {folder}: "{name.name}" is listed as the wrong kind of item')

        information = target.find(STANDARD_INFORMATION)
        flags, = struct.unpack_from('<I', information.value, 32)
        if number >= FIRST_USER_RECORD and (name.flags ^ flags) & COPIED_FLAGS:
            report(f'folder {folder}: "{name.name}" is listed with flags {name.flags:#x} instead of {flags:#x}')

        data = self.stream(number, DATA)
        if number >= FIRST_USER_RECORD and data and not target.is_folder and not name.name.startswith('$'):  # as in $Extend
            size = len(data.value) if data.is_resident else data.size
            clusters = sum(count for cluster, count in data.runs if cluster is not None)
            space = -(-size // 8) * 8 if data.is_resident else clusters * self.cluster_bytes
            if (name.size, name.allocated) != (size, space) and target.link_count - target.dos_names == 1:
                report(f'folder {folder}: "{name.name}" is listed with {name.size} bytes in {name.allocated} instead of {size} in {space}')

    def check_lists(self):
        """Two files keep a list of all object IDs and one of all links and other reparse points."""
        object_ids, reparse_points = set(), set()
        for number, record in self.records.items():
            if object_id := self.stream(number, OBJECT_ID):
                object_ids.add((object_id.value[:16], record.reference))

            if reparse_point := self.stream(number, REPARSE_POINT):
                reparse_points.add((self.contents(reparse_point)[:4], record.reference))

        listed_ids, listed_points = set(), set()
        for number, record in self.records.items():
            if self.stream(number, INDEX_ROOT, '$O') and parse_file_name(record.find(FILE_NAME).value).name == '$ObjId':
                for entry, key in self.index_entries(number, '$O'):
                    data_offset, = struct.unpack_from('<H', entry)
                    listed_ids.add((key, struct.unpack_from('<Q', entry, data_offset)[0]))

            if self.stream(number, INDEX_ROOT, '$R'):
                for _, key in self.index_entries(number, '$R'):
                    listed_points.add((key[:4], struct.unpack_from('<Q', key, 4)[0]))

        for what, expected, listed in ('object IDs', object_ids, listed_ids), ('reparse points', reparse_points, listed_points):
            for _, reference in expected ^ listed:
                report(f'record {record_number(reference)}: the list of all {what} does not agree with it')

    def index_entries(self, folder, name):
        """Yields all entries of a sorted index, such as that of a folder, and their keys."""
        root = self.stream(folder, INDEX_ROOT, name).value
        allocation = self.stream(folder, INDEX_ALLOCATION, name)
        bitmap = self.stream(folder, BITMAP, name)
        in_use = self.contents(bitmap) if bitmap else b''

        block_unit = self.cluster_bytes if self.cluster_bytes <= self.index_bytes else 512
        visited = set()

        def walk(node, header_offset):
            first, used = struct.unpack_from('<II', node, header_offset)
            position, end = header_offset + first, header_offset + used
            while True:
                length, key_length, flags = struct.unpack_from('<HHH', node, position + 8)
                if flags & ENTRY_HAS_CHILD:
                    yield from child(struct.unpack_from('<Q', node, position + length - 8)[0])

                if flags & ENTRY_IS_LAST:
                    return

                yield node[position:position + length], node[position + 16:position + 16 + key_length]
                position += length
                if position >= end:
                    report(f'folder {folder}: a node has no end')
                    return

        def child(vcn):
            offset = vcn * block_unit
            number = offset // self.index_bytes
            if number in visited:
                report(f'folder {folder}: node {number} is linked twice')
                return

            visited.add(number)

            if not has_bit(in_use, number):
                report(f'folder {folder}: node {number} is linked but marked as free')

            block = self.read_runs(allocation.runs, offset, self.index_bytes)
            try:
                node = apply_fixups(block, b'INDX')
            except Unreadable as error:
                report(f'folder {folder}: node {number} has {error}')
                return

            yield from walk(node, 24)

        yield from walk(root, 16)

        marked = {i for i in range(len(in_use) * 8) if has_bit(in_use, i)}
        if marked != visited:
            report(f'folder {folder}: nodes {sorted(marked ^ visited)[:5]} are marked but not linked')


class Record:
    def __init__(self, block, number):
        self.sequence, self.link_count, offset, flags = struct.unpack_from('<HHHH', block, 16)
        self.reference = number | self.sequence << 48
        self.base, = struct.unpack_from('<Q', block, 32)
        self.is_in_use = bool(flags & RECORD_IN_USE)
        self.is_folder = bool(flags & RECORD_IS_FOLDER)
        self.extensions = []
        self.attributes = list(self.parse_attributes(block, offset)) if self.is_in_use else []

    def parse_attributes(self, block, offset):
        while struct.unpack_from('<I', block, offset)[0] != END_OF_ATTRIBUTES:
            type, length, is_nonresident, name_length, name_offset = struct.unpack_from('<IIBBH', block, offset)
            attribute = block[offset:offset + length]
            name = attribute[name_offset:name_offset + 2 * name_length].decode('utf-16le')
            if is_nonresident:
                first_vcn, _, runs_offset = struct.unpack_from('<QQH', attribute, 16)
                sizes = struct.unpack_from('<QQQ', attribute, 40) if first_vcn == 0 else (0, 0, 0)
                yield Attribute(type, name, False, None, list(decode_runs(attribute[runs_offset:])), first_vcn, *sizes)
            else:
                size, value_offset = struct.unpack_from('<IH', attribute, 16)
                yield Attribute(type, name, True, attribute[value_offset:value_offset + size], [], 0, 0, size, size)

            offset += length

    def find(self, type):
        return next((a for a in self.attributes if a.type == type), None)

    @functools.cached_property
    def dos_names(self):
        return sum(1 for a in self.attributes if a.type == FILE_NAME and a.value[65] == DOS_NAME)


def open_image(file_name):
    with open(file_name, 'rb') as file:
        return mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ)


def print_problems():
    for problem in problems[:30]:
        print(problem)


def check_image(file_name):
    volume = Volume(open_image(file_name))
    volume.check()
    print_problems()
    print(f'{len(volume.records)} files and folders, {len(problems)} problems')
    return not problems


def kept_files(volume):
    files = {}
    for number, record in volume.records.items():
        name = record.find(FILE_NAME)
        if name and not record.is_folder and parse_file_name(name.value).name.startswith('kept'):
            files[parse_file_name(name.value).name] = volume.contents(volume.stream(number, DATA))

    return files


def check_every_step(image_name, log_name):
    data = bytearray(open_image(image_name))
    volume = Volume(data)
    volume.check()
    kept = kept_files(volume)
    assert kept and not problems

    log = open_image(log_name)
    position = steps = marked = 0
    while position < len(log):
        start, size = struct.unpack_from('<QQ', log, position)
        data[start:start + size] = log[position + 16:position + 16 + size]
        position += 16 + size
        steps += 1

        problems.clear()
        volume = Volume(data)
        volume.check()

        marked += IS_MARKED in problems
        is_safe = not problems or IS_MARKED in problems or problems == [MIRROR_IS_OUTDATED]  # which is a mark, too
        if not is_safe or any(SHARES_CLUSTERS in problem for problem in problems) or kept_files(volume) != kept:
            print_problems()
            print(f'not safe after step {steps}')
            return False

    print(f'safe after each of {steps} steps, {marked} of them with a mark, {len(problems)} problems at the end')
    return not problems


def main():
    is_ok = check_every_step(*sys.argv[2:4]) if sys.argv[1] == '--every-step' else check_image(sys.argv[1])
    sys.exit(0 if is_ok else 1)


if __name__ == '__main__':
    main()
