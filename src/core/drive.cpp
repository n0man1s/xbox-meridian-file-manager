// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/drive.h"

#include "core/mount.h"
#include "core/partition_table.h"

namespace {

const char* describeType(FileSystemType type)
{
    switch (type) {
    case FileSystemType::Unknown: return "Unknown format";
    case FileSystemType::Fat:     return "FAT";
    case FileSystemType::ExFat:   return "exFAT";
    case FileSystemType::Fatx:    return "FATX";
    case FileSystemType::Ntfs:    return "NTFS";
    }

    return "";
}

} // namespace

void Drive::refreshSpace()
{
    space = {};
    hasSpace = volume->querySpace(space) == Status::Ok && space.isComplete;
}

std::vector<Drive> openDrives(const std::shared_ptr<BlockDevice>& disk, const std::string& productName)
{
    std::vector<Partition> partitions;
    PartitionScheme scheme;
    const Status searched = findPartitions(*disk, partitions, scheme);
    if (searched == Status::DeviceRemoved)
        return {};

    if (searched != Status::Ok && partitions.empty())
        partitions.push_back({0, disk->sectorCount()});

    std::vector<Drive> usable;
    std::vector<Drive> unusable;
    for (const Partition& partition : partitions) {
        FileSystemType type = FileSystemType::Unknown;
        std::unique_ptr<Volume> volume;

        Drive drive;
        drive.description = productName.empty() ? "USB drive" : productName;
        drive.disk = {0, disk->sectorCount(), disk->sectorSize(), disk->isWritable(), 0};

        if (searched == Status::Ok)
            drive.partitioning = nameOf(scheme);

        // If a part of the table cannot be read, nobody knows what else is on the disk. All of it is unreadable then.
        drive.status = searched == Status::Ok ? mountPartition(disk, partition, scheme, type, volume) : searched;

        if (!volume) {
            drive.format = drive.status == Status::IoError ? "Unreadable" : describeType(type);
            unusable.push_back(std::move(drive));
            continue;
        }

        drive.format = volume->fileSystemName();

        if (const std::string label = volume->label(); !label.empty())
            drive.description = label;

        drive.volume = std::move(volume);
        drive.space.isComplete = false;
        usable.push_back(std::move(drive));
    }

    for (Drive& drive : usable)
        drive.disk.hiddenPartitions = uint32_t(unusable.size());

    return usable.empty() ? unusable : usable;
}
