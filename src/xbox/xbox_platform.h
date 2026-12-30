// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/platform.h"
#include "xbox/storage_worker.h"
#include "xbox/television.h"

// Connects the user interface with the hardware of the console.
class XboxPlatform final : public Platform {
public:
    // Switches the television on and starts looking for gamepads and drives.
    XboxPlatform();

    void show(const Canvas& canvas, const Rect& area) override { television_.show(canvas, area); }
    void waitForNextFrame() override { television_.waitForNextFrame(); }
    uint32_t milliseconds() override;
    ButtonSet heldButtons() override;

    void runOnWorker(std::function<void()> job) override { storageWorker_.add(std::move(job)); }
    std::vector<Drive> drives() override { return storageWorker_.driveManager().drives(); }
    uint32_t drivesRevision() override { return storageWorker_.driveManager().revision(); }
    void refreshDrives() override { storageWorker_.driveManager().refreshAll(); }

    Status formatDisk(const Drive& drive, const FormatSettings& settings, ProgressListener& listener) override
    {
        return storageWorker_.driveManager().formatDisk(drive, settings, listener);
    }

    void launch(const Drive& drive, const std::string& path) override;
    void returnToDashboard() override;

private:
    Television television_; // the first member, so that nothing delays the picture
    StorageWorker storageWorker_;
};
