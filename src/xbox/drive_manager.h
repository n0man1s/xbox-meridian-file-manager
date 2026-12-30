// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/disk_format.h"
#include "core/drive.h"
#include "xbox/hard_drive.h"
#include "xbox/usb_disk.h"

#include <mutex>
#include <set>
#include <vector>

// Keeps the list of drives up to date: hard drive partitions, the disc in the
// DVD drive, and every partition of every USB device.
//
// Changes belong to the storage worker. The list may be read from any thread.
class DriveManager {
public:
    // Opens the hard drive, whose large partitions follow in the background. To be called once, before refresh(), so
    // that C: is the first drive that appears and the cursor is on it.
    void openHardDrive() { hardDrive_.open(); }

    // Looks for changes. Cheap when there are none. Returns whether there is more to do right away.
    bool refresh();

    // Looks for changes and asks all volumes for their free space, for use after something was written.
    void refreshAll();

    // Erases the whole USB disk that has this drive on it. All of its drives are replaced by one with the same name.
    Status formatDisk(const Drive& drive, const FormatSettings& settings, ProgressListener& listener);

    // Contains a placeholder for a partition of the hard drive that takes long to open, and for every USB device that
    // is plugged in but not ready yet, even while the storage worker is busy with a job and has not noticed it.
    std::vector<Drive> drives() const;

    // Grows whenever the list changes.
    uint32_t revision() const;

private:
    struct UsbUnit {
        enum class State : uint8_t {
            Empty, // a card reader's slot without a card
            GettingReady, // the drive has asked for patience
            Settled, // opened, or impossible to open
        };

        std::shared_ptr<UsbTransport> transport;
        uint8_t unit = 0;
        State state = State::Empty;
        unsigned long gettingReadySince = 0; // in milliseconds, like GetTickCount()
        std::shared_ptr<UsbDisk> disk; // null when there is nothing to open
        uint32_t diskId = 0;
        std::shared_ptr<DetachableDevice> access; // through which the volumes of the drives reach the disk
        bool needsMeasuring = false; // the free space is not known yet
        std::vector<Drive> drives;
    };

    bool refreshDisc();
    void refreshUsbUnits();
    bool refreshMedium(UsbUnit& unit);
    void openUnit(UsbUnit& unit);
    void addPartitions(UsbUnit& unit, const std::vector<std::string>& formerNames = {});
    void addBrokenDrive(UsbUnit& unit);
    bool measureNewDrives();
    std::string unusedUsbName() const;
    void retire(std::vector<Drive>& drives);
    void publish();

    HardDrive hardDrive_;

    unsigned long lastTrayState_ = 0; // 0: not known yet
    unsigned long lastTrayChanges_ = 0; // how often the kernel has seen the tray move
    int discAttemptsLeft_ = 0;
    unsigned long lastDiscAttempt_ = 0; // in milliseconds, like GetTickCount()
    std::vector<Drive> disc_; // empty or a single entry

    std::vector<UsbUnit> usbUnits_;
    uint32_t lastDiskId_ = 0;

    // Volumes of drives that are gone. They wait here until nobody shows them
    // anymore, so that they are always destroyed by the storage worker.
    std::vector<std::shared_ptr<Volume>> retiredVolumes_;

    mutable std::mutex mutex_; // guards what follows
    std::vector<Drive> otherDrives_; // all except the partitions of the hard drive
    std::set<uint32_t> settledDevices_; // the ids of the known USB devices, except those that are still getting ready
    uint32_t revision_ = 0;
};
