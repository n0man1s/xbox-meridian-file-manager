// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/block_device.h"
#include "core/volume.h"

#include <memory>
#include <string>
#include <vector>

// The USB disk that a drive is on. It can only be formatted as a whole.
struct DiskInfo {
    // No other disk ever gets the same one. 0: nothing that could be formatted, such as the drives of the Xbox itself.
    uint32_t id = 0;
    uint64_t sectorCount = 0;
    uint32_t sectorSize = 0;
    bool isWritable = false;
    uint32_t hiddenPartitions = 0; // cannot be read, and are not listed because others can

    uint64_t sizeInBytes() const { return sectorCount * sectorSize; }
};

// One entry of the drive list: a mounted volume, or something that was found but cannot be opened (yet).
struct Drive {
    std::string name; // short and unique, such as "E:" or "USB1:". Starts every path that is shown.
    std::string description; // such as "Xbox HDD" or the name of a flash drive
    std::string format; // such as "FAT32"
    std::string partitioning; // such as "GPT". Empty for a disc.
    std::shared_ptr<Volume> volume; // null when the drive cannot be opened
    Status status = Status::Ok; // why it cannot be opened

    // Whether the drive has only just been plugged in, or takes long to open. It has no format until it is ready, and
    // if it is a USB drive, no name either.
    bool isGettingReady() const { return status == Status::NotReady; }

    // "USB1: Cruzer Blade"
    std::string title() const { return name.empty() ? description : name + " " + description; }

    // Kernel path of the volume. Empty for drives that the Xbox kernel knows
    // nothing about, from which it cannot start programs either.
    std::string kernelDevice;

    uint32_t usbDevice = 0; // tells USB devices apart even while the drive has no name. 0 for all other drives
    DiskInfo disk;

    bool hasSpace = false;
    SpaceInfo space; // not complete while the free space is still being counted

    // Asks the volume for its free space, which may take several calls for a large drive.
    void refreshSpace();
};

// Opens the drives on a USB disk: one for each partition, or one for the whole disk if it has none. Partitions that
// cannot be read are only worth a line if there is nothing else to show. Returns nothing if the disk was removed.
// The caller has to add the name, DiskInfo::id and the free space.
std::vector<Drive> openDrives(const std::shared_ptr<BlockDevice>& disk, const std::string& productName);
