// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/format_drive.h"

#include "core/partition_table.h"
#include "core/path.h"
#include "ui/dialogs.h"
#include "ui/keyboard_dialog.h"
#include "ui/operation_dialog.h"
#include "ui/text_layout.h"

#include <algorithm>

namespace {

constexpr char DEFAULT_LABEL[] = "USB DRIVE";
constexpr int LINE_WIDTH = 390; // names that do not fit into a line of the warning are shortened

// What would be lost with a drive.
struct Contents {
    Drive drive;
    std::string label;
    Status listed = Status::Unsupported;
    std::vector<Entry> items; // in the root folder
};

// Looks at everything on a disk, which may have several drives. They are all erased together.
std::vector<Contents> inspectDisk(Screen& screen, uint32_t diskId)
{
    std::vector<Contents> found;
    for (const Drive& drive : screen.platform().drives()) {
        if (drive.disk.id == diskId)
            found.push_back({drive, "", Status::Unsupported, {}});
    }

    runAndWait(screen, [&found] {
        for (Contents& contents : found) {
            if (!contents.drive.volume)
                continue;

            contents.label = contents.drive.volume->label();
            contents.listed = contents.drive.volume->list(path::ROOT, contents.items);
        }
    });

    return found;
}

// "“Games”, “Music”, “Saves” and 4 more"
std::string describeContents(const Contents& contents)
{
    constexpr size_t MAX_NAMES = 3;

    if (contents.listed != Status::Ok)
        return "Unknown contents";
    if (contents.items.empty())
        return "Empty";

    const size_t count = std::min(contents.items.size(), MAX_NAMES);
    const std::string rest = contents.items.size() > count
                               ? " and " + std::to_string(contents.items.size() - count) + " more"
                               : "";

    std::string text;
    int widthLeft = LINE_WIDTH - BODY_FONT.widthOf(rest);
    for (size_t i = 0; i < count; ++i) {
        // What a short name does not need is left for the others.
        const std::string separator = i == 0 ? "" : ", ";
        const int nameWidth = widthLeft / int(count - i) - BODY_FONT.widthOf(separator + inQuotes(""));
        const std::string item = separator + inQuotes(fitName(BODY_FONT, contents.items[i].name, nameWidth));
        widthLeft -= BODY_FONT.widthOf(item);
        text += item;
    }

    return text + rest;
}

// "USB1: Cruzer Blade, FAT32, 3.2 GB used"
std::string describeDrive(const Drive& drive)
{
    std::string facts = ", " + drive.format;
    if (drive.hasSpace)
        facts += ", " + formatBytes(drive.space.totalBytes - drive.space.freeBytes) + " used";

    return fitName(BODY_FONT, drive.title(), LINE_WIDTH - BODY_FONT.widthOf(facts)) + facts;
}

std::string describeLoss(const std::vector<Contents>& disk)
{
    constexpr size_t MAX_DRIVES = 3;
    std::string text;
    for (size_t i = 0; i < disk.size() && i < MAX_DRIVES; ++i)
        text += describeDrive(disk[i].drive) + "\n" + describeContents(disk[i]) + "\n";

    if (disk.size() > MAX_DRIVES)
        text += "and " + formatCount(uint32_t(disk.size() - MAX_DRIVES), "more drive", "more drives") + "\n";

    if (const uint32_t hidden = disk[0].drive.disk.hiddenPartitions; hidden > 0)
        text += "and " + formatCount(hidden, "unreadable partition", "unreadable partitions") + "\n";

    return text;
}

// What else the user may not think of.
std::string describeConsequences(const Drive& drive)
{
    if (drive.partitioning == nameOf(PartitionScheme::Xbox))
        return "\nThis looks like an Xbox hard drive. The Xbox will no longer start from it.";

    const bool isMemoryUnit = drive.format == "FATX" && drive.partitioning == nameOf(PartitionScheme::None);
    return isMemoryUnit ? "\nThis is a memory unit. Games will no longer save to it." : "";
}

bool confirmLoss(Screen& screen, const std::vector<Contents>& disk, const FormatSettings& settings)
{
    const Drive& drive = disk[0].drive;
    const std::string message = describeLoss(disk) + "\nEverything will be permanently erased.\nNew: "
                              + inQuotes(settings.label) + ", " + nameOf(settings.format) + ", "
                              + formatBytes(drive.disk.sizeInBytes()) + describeConsequences(drive);

    // The cursor starts on "Cancel", so pressing A once more than intended does no harm.
    return choose(screen, "Erase entire drive?", message, {"Cancel", "Erase"}) == 1;
}

// Returns false when the user gives up, or if there is nothing to choose from.
bool chooseFormat(Screen& screen, const std::string& title, const DiskInfo& disk, DiskFormat& format)
{
    std::vector<DiskFormat> formats;
    std::vector<std::string> names;
    for (const DiskFormat candidate : {DiskFormat::Fat32, DiskFormat::ExFat}) {
        if (canHaveFormat(disk.sectorCount, disk.sectorSize, candidate)) {
            formats.push_back(candidate);
            names.push_back(nameOf(candidate));
        }
    }

    if (formats.empty()) {
        showMessage(screen, title, "Drive is too small");
        return false;
    }

    const bool hasFat32 = formats[0] == DiskFormat::Fat32;
    const char* const message = hasFat32 ? "FAT32: works almost everywhere, files up to 4 GB\n"
                                           "exFAT: larger files, but few other Xbox programs read it"
                                         : "Only exFAT is possible. Few other Xbox programs read it.";

    const int choice = choose(screen, title, message, names);
    if (choice == NO_CHOICE)
        return false;

    format = formats[choice];
    return true;
}

// A name for the formatted drive that the user may want to keep, or a usual one.
std::string suggestLabel(const std::string& oldLabel, const NameRules& rules)
{
    const std::string label = makeLegalName(oldLabel, rules);
    const bool isReadable = label.find_first_not_of("_ ") != std::string::npos; // illegal characters have become '_'
    return isReadable ? label : DEFAULT_LABEL;
}

void showResult(Screen& screen, const std::string& title, uint32_t diskId, Status status)
{
    const std::vector<Drive> drives = screen.platform().drives();
    const auto drive = std::find_if(drives.begin(), drives.end(),
                                    [diskId](const Drive& drive) { return drive.disk.id == diskId; });
    const bool isPresent = drive != drives.end();
    const bool isUsable = isPresent && drive->volume;

    std::string message = describe(status);
    if (status == Status::Ok && isUsable)
        message = drive->title() + " ready, " + formatBytes(drive->space.freeBytes)
                + " free.\n\n"
                  "Unplug it before using the Microsoft dashboard, which can erase USB drives without asking.";
    else if (status == Status::Ok)
        message = "Formatted, but the drive cannot be opened";
    else if (!isPresent)
        message += ". The drive may have to be formatted before use.";
    else if (!isUsable && status != Status::Unreliable) // that one should not be used at all
        message += ". Format the drive before use.";

    showMessage(screen, title, message);
}

} // namespace

void formatDrive(Screen& screen, const Drive& drive)
{
    const std::string title = "Format " + drive.name;
    const DiskInfo disk = drive.disk;
    if (!disk.isWritable) {
        showMessage(screen, title, describe(Status::ReadOnly));
        return;
    }

    FormatSettings settings;
    if (!chooseFormat(screen, title, disk, settings.format))
        return;

    std::vector<Contents> contents = inspectDisk(screen, disk.id);
    if (contents.empty()) {
        showMessage(screen, title, describe(Status::DeviceRemoved));
        return;
    }

    // The warning only has room for the first ones. The chosen one has to be among them.
    std::stable_partition(contents.begin(), contents.end(),
                          [&drive](const Contents& candidate) { return candidate.drive.name == drive.name; });

    const char* const nameTitle = settings.format == DiskFormat::Fat32 ? "Drive name (capitals only)" : "Drive name";
    const NameRules& rules = labelRulesOf(settings.format);
    settings.label = suggestLabel(contents[0].label, rules);
    if (!editName(screen, nameTitle, rules, settings.label) || !confirmLoss(screen, contents, settings))
        return;

    Platform& platform = screen.platform();
    const Status status = OperationDialog(screen).run("Formatting: do not unplug", [&](OperationListener& listener) {
        return platform.formatDisk(drive, settings, listener);
    });

    showResult(screen, title, disk.id, status);
}
