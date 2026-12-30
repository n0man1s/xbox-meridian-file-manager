// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/drive_notice.h"

#include "ui/icons.h"
#include "ui/text_layout.h"

#include <algorithm>
#include <utility>

namespace {

constexpr uint32_t NEWS_DURATION_MS = 5000;
constexpr int ICON_AREA_WIDTH = ICON_WIDTH + 6;
constexpr int MAX_TEXT_WIDTH = DriveNotice::WIDTH - ICON_AREA_WIDTH - 2 * theme::PADDING;

} // namespace

bool DriveNotice::update()
{
    const uint32_t now = platform_.milliseconds();
    if (platform_.drivesRevision() != drivesRevision_)
        followDrives(now);

    if (now - newsSince_ >= NEWS_DURATION_MS)
        arrivals_.clear();

    const bool hasSpinner = isWaiting() && arrivals_.empty(); // news comes first
    const uint32_t spinnerStep = hasSpinner ? now / SPINNER_INTERVAL_MS : 0;
    std::string text = hasSpinner ? describeWaiting() : describeArrivals();
    const bool hasChanged = text != text_ || spinnerStep != spinnerStep_;

    text_ = std::move(text);
    hasSpinner_ = hasSpinner;
    spinnerStep_ = spinnerStep;
    return hasChanged;
}

void DriveNotice::followDrives(uint32_t now)
{
    drivesRevision_ = platform_.drivesRevision();
    const int previousWaitingUsbCount = std::exchange(waitingUsbCount_, 0);
    openingPartition_.clear();

    std::set<std::string> names;
    std::vector<Arrival> newArrivals;
    for (const Drive& drive : platform_.drives()) {
        if (drive.isGettingReady()) {
            const bool isPartition = !drive.name.empty(); // USB drives only get a name when they are ready
            if (isPartition)
                openingPartition_ = drive.name;
            else
                ++waitingUsbCount_;

            continue;
        }

        names.insert(drive.name);
        const bool isUsbDrive = drive.kernelDevice.empty();
        if (isUsbDrive && knownDrives_.count(drive.name) == 0)
            newArrivals.push_back({drive.title(), drive.volume != nullptr});
    }

    const bool isAnyGone = !std::includes(names.begin(), names.end(), knownDrives_.begin(), knownDrives_.end());
    if (isAnyGone || waitingUsbCount_ > previousWaitingUsbCount)
        arrivals_.clear(); // may be about the one that is gone, and must not hide that another one was plugged in

    if (!newArrivals.empty())
        newsSince_ = now;

    arrivals_.insert(arrivals_.end(), newArrivals.begin(), newArrivals.end());
    knownDrives_ = std::move(names);
}

std::string DriveNotice::describeWaiting() const
{
    if (isStorageBusy_ && waitingUsbCount_ > 0)
        return waitingUsbCount_ == 1 ? "USB drive waiting" : std::to_string(waitingUsbCount_) + " USB drives waiting";
    if (waitingUsbCount_ == 0)
        return "Loading " + openingPartition_ + "\u2026";

    const std::string usbDrives = waitingUsbCount_ == 1 ? "USB drive"
                                                        : std::to_string(waitingUsbCount_) + " USB drives";
    return "Loading " + (openingPartition_.empty() ? "" : openingPartition_ + " and ") + usbDrives + "\u2026";
}

// "USB1: Cruzer Blade ready" or "2 USB drives ready". Those that cannot be
// opened are only mentioned if there is no better news.
std::string DriveNotice::describeArrivals() const
{
    if (arrivals_.empty())
        return "";

    const auto isUsable = [](const Arrival& arrival) { return arrival.isUsable; };
    const size_t usableCount = std::count_if(arrivals_.begin(), arrivals_.end(), isUsable);
    const size_t count = usableCount > 0 ? usableCount : arrivals_.size();
    const std::string outcome = usableCount == 0 ? " cannot be opened" : " ready";
    if (count > 1)
        return std::to_string(count) + " USB drives" + outcome;

    const Arrival& arrival = usableCount == 0 ? arrivals_[0]
                                              : *std::find_if(arrivals_.begin(), arrivals_.end(), isUsable);
    return fitName(BODY_FONT, arrival.title, MAX_TEXT_WIDTH - BODY_FONT.widthOf(outcome)) + outcome;
}

void DriveNotice::draw(Canvas& canvas) const
{
    if (text_.empty())
        return;

    Rect box = AREA;
    box.width = ICON_AREA_WIDTH + BODY_FONT.widthOf(text_) + 2 * theme::PADDING;
    box.x = AREA.right() - box.width;
    canvas.fill(box, theme::PANEL_HEADER);
    canvas.drawFrame(box, theme::ACCENT);

    Rect content = box.inset(theme::PADDING, 0);
    if (hasSpinner_)
        drawSpinner(canvas, content, spinnerStep_);
    else
        drawIcon(canvas, content, Icon::Drive);

    content.x += ICON_AREA_WIDTH;
    canvas.drawText(BODY_FONT, content, theme::TEXT, text_);
}
