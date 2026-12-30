// SPDX-License-Identifier: GPL-3.0-or-later
#include "xbox/hard_drive.h"

#include "core/partition_table.h"
#include "xbox/kernel_volume.h"

#include <windows.h>

namespace {

struct HardDrivePartition {
    char letter;
    int number;
};

// The letters that every Xbox program uses. The cache partitions X, Y and Z are
// left out because games erase them at will.
constexpr HardDrivePartition STANDARD_PARTITIONS[] = {{'C', 2}, {'E', 1}};
constexpr HardDrivePartition FIRST_EXTRA_PARTITION = {'F', 6};
constexpr int LAST_EXTRA_PARTITION_NUMBER = 14; // the most that a modified kernel supports

constexpr char DESCRIPTION[] = "Xbox HDD";

// Most partitions are opened, or found missing, before anybody could read a notice about it.
constexpr DWORD PATIENCE_MS = 200;

std::string deviceOf(int number)
{
    return "\\Device\\Harddisk0\\Partition" + std::to_string(number);
}

} // namespace

void HardDrive::open()
{
    for (const HardDrivePartition& partition : STANDARD_PARTITIONS)
        openPartition(partition.letter, partition.number);

    CloseHandle(CreateThread(nullptr, 0, threadMain, this, 0, nullptr));
}

std::vector<Drive> HardDrive::partitions() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Drive> partitions = ready_;
    if (isKeepingUserWaiting()) {
        Drive& placeholder = partitions.emplace_back();
        placeholder.name = openingName_;
        placeholder.description = DESCRIPTION;
        placeholder.status = Status::NotReady;
    }

    return partitions;
}

uint32_t HardDrive::revision() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    // Twice, so that it also grows when a partition that kept the user waiting is finished.
    return 2 * triedCount_ + (isKeepingUserWaiting() ? 1 : 0);
}

void HardDrive::refreshSpace()
{
    // Partitions are only ever added at the end, so the lock is not needed while the kernel answers.
    std::vector<Drive> partitions;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        partitions = ready_;
    }

    for (Drive& partition : partitions)
        partition.refreshSpace();

    std::lock_guard<std::mutex> lock(mutex_);
    for (size_t i = 0; i < partitions.size(); ++i) {
        ready_[i].space = partitions[i].space;
        ready_[i].hasSpace = partitions[i].hasSpace;
    }
}

unsigned long __stdcall HardDrive::threadMain(void* self)
{
    static_cast<HardDrive*>(self)->openExtraPartitions();
    return 0;
}

void HardDrive::openExtraPartitions()
{
    char letter = FIRST_EXTRA_PARTITION.letter;
    for (int number = FIRST_EXTRA_PARTITION.number; number <= LAST_EXTRA_PARTITION_NUMBER; ++number)
        openPartition(letter++, number);
}

void HardDrive::openPartition(char letter, int number)
{
    const std::string name = {letter, ':'};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        openingName_ = name;
        openingSince_ = GetTickCount();
    }

    Drive drive;
    const Status status = openKernelDrive(deviceOf(number), name, DESCRIPTION, drive);
    drive.partitioning = nameOf(PartitionScheme::Xbox);

    std::lock_guard<std::mutex> lock(mutex_);
    if (status == Status::Ok)
        ready_.push_back(std::move(drive));

    openingName_.clear();
    ++triedCount_;
}

// To be called with the mutex.
bool HardDrive::isKeepingUserWaiting() const
{
    return !openingName_.empty() && GetTickCount() - openingSince_ >= PATIENCE_MS;
}
