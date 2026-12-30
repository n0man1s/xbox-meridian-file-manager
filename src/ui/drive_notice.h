// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/platform.h"
#include "ui/theme.h"

#include <set>
#include <string>
#include <vector>

// A box in the corner of the screen about drives that are not ready yet: USB drives that were
// plugged in, and large partitions of the hard drive after the start. It shows a spinner until
// they are ready, and then for a few seconds what has become of the USB drives. Screen draws it
// in front of everything else, as the user may be in the middle of anything when a drive is plugged in.
class DriveNotice {
public:
    // The part of the screen that belongs to the notice. The box takes as much of it as it needs.
    static constexpr int WIDTH = 318;
    static constexpr Rect AREA = {theme::SAFE_AREA.right() - WIDTH, theme::HINTS_AREA.y, WIDTH, theme::HINTS_HEIGHT};

    explicit DriveNotice(Platform& platform) : platform_(platform) {}

    // Looks at the drives and the clock. Returns whether the notice has changed since the last call.
    bool update();

    // While files are being copied, new USB drives have to wait until that is done.
    void setStorageBusy(bool isBusy) { isStorageBusy_ = isBusy; }

    // Draws nothing if there is no news.
    void draw(Canvas& canvas) const;

private:
    struct Arrival {
        std::string title;
        bool isUsable;
    };

    void followDrives(uint32_t now);
    bool isWaiting() const { return waitingUsbCount_ > 0 || !openingPartition_.empty(); }
    std::string describeWaiting() const;
    std::string describeArrivals() const;

    Platform& platform_;
    bool isStorageBusy_ = false;
    uint32_t drivesRevision_ = 0;
    std::set<std::string> knownDrives_; // the names of all drives that are ready
    int waitingUsbCount_ = 0;           // USB drives that are not
    std::string openingPartition_;      // a partition of the hard drive that is not, or empty
    std::vector<Arrival> arrivals_;     // the news: drives that have become ready
    uint32_t newsSince_ = 0;

    // What draw() shows.
    std::string text_;
    bool hasSpinner_ = false;
    uint32_t spinnerStep_ = 0;
};
