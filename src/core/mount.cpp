// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/mount.h"

#include "core/buffered_device.h"
#include "core/cached_device.h"
#include "core/fat_volume.h"
#include "core/fatx_volume.h"
#include "core/ntfs_volume.h"

Status mountPartition(std::shared_ptr<BlockDevice> disk, const Partition& partition, PartitionScheme scheme,
                      FileSystemType& type, std::unique_ptr<Volume>& volume)
{
    auto sectors = std::make_shared<PartitionDevice>(std::move(disk), partition.firstSector, partition.sectorCount);
    if (const Status status = identifyFileSystem(*sectors, type); status != Status::Ok)
        return status;

    if (type == FileSystemType::Ntfs)
        return NtfsVolume::mount(std::move(sectors), volume); // has a cache of its own

    auto device = std::make_shared<CachedDevice>(std::make_shared<BufferedDevice>(std::move(sectors)));

    switch (type) {
    case FileSystemType::Fat:
    case FileSystemType::ExFat: return FatVolume::mount(std::move(device), volume);
    case FileSystemType::Fatx:
        // The Xbox formats a memory unit as a whole, without any partitions.
        return FatxVolume::mount(std::move(device),
                                 scheme == PartitionScheme::None ? FatxMedium::MemoryUnit : FatxMedium::HardDrive,
                                 volume);
    default: return Status::Unsupported;
    }
}
