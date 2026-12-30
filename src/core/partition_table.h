// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/block_device.h"

#include <vector>

struct Partition {
    uint64_t firstSector = 0;
    uint64_t sectorCount = 0;
};

// The kind of table that divides a disk into partitions.
enum class PartitionScheme : uint8_t { None, Mbr, Gpt, Xbox };

// Such as "MBR", for the list of drives.
const char* nameOf(PartitionScheme scheme);

enum class FileSystemType : uint8_t { Unknown, Fat, ExFat, Fatx, Ntfs };

// Recognizes a file system by its first sector, without trusting partition type codes.
Status identifyFileSystem(BlockDevice& device, FileSystemType& type);

// Finds every partition of a disk, whichever way it was laid out:
//   - no partition table at all ("superfloppy", also how Xbox memory units are formatted)
//   - MBR with primary and logical partitions
//   - GPT, falling back to its backup copy when the first one is damaged
//   - an Xbox hard drive attached through USB
// A disk without a recognizable layout yields one partition that spans all of it.
Status findPartitions(BlockDevice& disk, std::vector<Partition>& partitions, PartitionScheme& scheme);

// Where the partitions of an Xbox hard drive without a table are, as far as they fit on the disk.
// findPartitions() recognizes such a drive by the signature in the first sector of the first one.
std::vector<Partition> standardXboxPartitions(const BlockDevice& disk);

// Gives a disk a table without any partitions. A disk without a table might be taken for one from an Xbox.
Status writeEmptyPartitionTable(BlockDevice& disk);

// Gives a disk a new table with a single partition for FAT32, exFAT or NTFS: an MBR, or a GPT if the disk is too
// large for that. A GPT takes the first and the last 40 sectors at most, which have to be outside of the partition.
// `uniqueNumber` has to be another one for every disk, because Windows tells disks apart by their tables.
Status writePartitionTable(BlockDevice& disk, const Partition& partition, FileSystemType type, uint64_t uniqueNumber);
