// SPDX-License-Identifier: GPL-3.0-or-later
#include "xbox/storage_worker.h"

#include <windows.h>

namespace {

constexpr DWORD DRIVE_REFRESH_INTERVAL_MS = 500;

// Copying a folder tree calls itself for every level of the tree.
constexpr SIZE_T STACK_BYTES = 256 * 1024;

} // namespace

void StorageWorker::start()
{
    jobAdded_ = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    CloseHandle(CreateThread(nullptr, STACK_BYTES, threadMain, this, 0, nullptr));
}

void StorageWorker::add(std::function<void()> job)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        jobs_.push_back(std::move(job));
    }

    SetEvent(jobAdded_);
}

unsigned long __stdcall StorageWorker::threadMain(void* self)
{
    static_cast<StorageWorker*>(self)->run();
    return 0;
}

void StorageWorker::run()
{
    driveManager_.openHardDrive();

    for (;;) {
        const bool hasMoreToDo = driveManager_.refresh();

        // Not std::condition_variable::wait_for. In nxdk it returns too early, and its
        // clock overflows every 25 seconds, which can make it wait forever.
        WaitForSingleObject(jobAdded_, hasMoreToDo ? 0 : DRIVE_REFRESH_INTERVAL_MS);

        while (const std::function<void()> job = takeJob())
            job();
    }
}

std::function<void()> StorageWorker::takeJob()
{
    std::lock_guard<std::mutex> lock(mutex_);

    if (jobs_.empty())
        return nullptr;

    std::function<void()> job = std::move(jobs_.front());
    jobs_.pop_front();
    return job;
}
