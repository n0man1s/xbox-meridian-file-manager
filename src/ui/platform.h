// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/disk_format.h"
#include "core/drive.h"
#include "ui/canvas.h"
#include "ui/input.h"

#include <functional>
#include <vector>

// Everything the user interface needs from the machine it runs on. The app
// implements this with the Xbox hardware, the tests with a PC.
class Platform {
public:
    virtual ~Platform() = default;

    // Brings a part of the canvas to the screen. The rest of the screen stays as it is.
    virtual void show(const Canvas& canvas, const Rect& area) = 0;
    virtual void waitForNextFrame() = 0;
    virtual uint32_t milliseconds() = 0; // since some moment in the past
    virtual ButtonSet heldButtons() = 0;

    // Runs `job` on the storage worker, the only thread that may use a Volume.
    virtual void runOnWorker(std::function<void()> job) = 0;

    virtual std::vector<Drive> drives() = 0; // including those that are still getting ready
    virtual uint32_t drivesRevision() = 0; // changes together with drives()

    // Notices removed drives and updates the free space of all others. Only for the storage worker.
    virtual void refreshDrives() = 0;

    // Erases the whole USB disk that has this drive on it. All of its drives are replaced
    // by one with the same name. Only for the storage worker.
    virtual Status formatDisk(const Drive& drive, const FormatSettings& settings, ProgressListener& listener) = 0;

    // Starts another program and only returns if that fails.
    virtual void launch(const Drive& drive, const std::string& path) = 0;

    virtual void returnToDashboard() = 0;
};
