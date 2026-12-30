// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "xbox/drive_manager.h"

#include <deque>
#include <functional>
#include <mutex>

// The one thread that touches drives, except that HardDrive opens large partitions on
// its own. It runs jobs in the order in which they are added and looks for new drives
// whenever there is nothing else to do.
class StorageWorker {
public:
    // Call once. The thread runs until the console leaves the app.
    void start();

    void add(std::function<void()> job);

    DriveManager& driveManager() { return driveManager_; }

private:
    static unsigned long __stdcall threadMain(void* self);
    void run();

    // The oldest job, or an empty function if there is none.
    std::function<void()> takeJob();

    DriveManager driveManager_;
    void* jobAdded_ = nullptr; // event
    std::mutex mutex_;         // guards jobs_
    std::deque<std::function<void()>> jobs_;
};
