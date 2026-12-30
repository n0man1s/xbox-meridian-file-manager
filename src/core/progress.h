// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>

struct Progress {
    enum class Activity : uint8_t {
        // Files
        Measuring,
        CheckingSpace,
        Copying,
        Moving,
        Deleting,

        // A whole disk
        Erasing,
        Formatting,
        Verifying,
    };

    Activity activity = Activity::Measuring;
    std::string itemPath;     // what is being worked on, on the source volume
    uint32_t itemsDone = 0;
    uint32_t itemsTotal = 0;  // 0 while unknown
    uint64_t bytesDone = 0;   // including files that were skipped
    uint64_t bytesTotal = 0;  // 0 while unknown
    uint64_t bytesCopied = 0; // what has really been transferred, including attempts that failed
};

// Follows a long job. Called on the thread that runs it.
class ProgressListener {
public:
    virtual ~ProgressListener() = default;

    virtual void onProgress(const Progress& progress) = 0;
    virtual bool isCancelRequested() = 0;
};
