// SPDX-License-Identifier: GPL-3.0-or-later
//
// Prints what the app finds on a disk image, the partition scheme and then one word
// per partition, so that tests/run.sh can compare it with what the partitioning tools were told to do.
//
// usage: partition_test <image>

#include "check.h"
#include "core/partition_table.h"
#include "image_device.h"

int main(int argumentCount, char** arguments)
{
    CHECK(argumentCount == 2);
    const auto disk = std::make_shared<ImageDevice>(arguments[1]);

    std::vector<Partition> partitions;
    PartitionScheme scheme;
    CHECK_OK(findPartitions(*disk, partitions, scheme));
    std::printf("%s ", nameOf(scheme));

    constexpr const char* TYPE_NAMES[] = {"unknown", "fat", "exfat", "fatx", "ntfs"};
    for (const Partition& partition : partitions) {
        PartitionDevice device(disk, partition.firstSector, partition.sectorCount);
        FileSystemType type;
        CHECK_OK(identifyFileSystem(device, type));
        std::printf("%llu+%llu:%s ", (unsigned long long)partition.firstSector,
                    (unsigned long long)partition.sectorCount, TYPE_NAMES[int(type)]);
    }

    std::printf("\n");
}
