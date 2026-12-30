// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/drive.h"

#include <mutex>
#include <vector>

// The partitions of the Xbox's own hard drive.
//
// The kernel counts the free clusters of a partition before the first file on it is opened,
// again for every program that is started. For a large F: this means reading tens of
// megabytes in pieces of 4 KB, which takes seconds. So F: and the partitions behind it are
// opened by a thread of their own, and each of them can be used as soon as it is ready.
class HardDrive {
public:
    // Opens C: and E:, which are small on every Xbox, and starts to open the others. Call once.
    void open();

    // The partitions that are ready, and a placeholder for one that keeps the user waiting. For any thread.
    std::vector<Drive> partitions() const;

    // Grows whenever a partition or the placeholder is added or goes, but not after refreshSpace(). For any thread.
    uint32_t revision() const;

    // Asks all partitions that are ready for their free space. Only for the storage worker.
    void refreshSpace();

private:
    static unsigned long __stdcall threadMain(void* self);
    void openExtraPartitions();
    void openPartition(char letter, int number);
    bool isKeepingUserWaiting() const;

    mutable std::mutex mutex_; // guards what follows
    std::vector<Drive> ready_;
    uint32_t triedCount_ = 0; // partitions that were opened, or found not to exist
    std::string openingName_; // the partition that is being opened, or empty
    unsigned long openingSince_ = 0; // in milliseconds, like GetTickCount()
};
