// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/block_device.h"
#include "core/name_rules.h"
#include "core/progress.h"

#include <string>

enum class DiskFormat : uint8_t { Fat32, ExFat };

struct FormatSettings {
    DiskFormat format = DiskFormat::Fat32;
    std::string label; // the name of the drive. Has to follow labelRulesOf(format).
};

const char* nameOf(DiskFormat format);
const NameRules& labelRulesOf(DiskFormat format);

// Whether a disk is neither too small nor too large for a format.
bool canHaveFormat(uint64_t sectorCount, uint32_t sectorSize, DiskFormat format);

// Erases a whole disk and gives it a single partition with an empty file system.
//
// The caller has to make sure that nobody uses the disk anymore, and that it is the right one.
//
// Everything that is written is read back and compared. The partition table comes last, so a disk
// that was pulled out, has failed or whose formatting was canceled is not mistaken for a finished one.
Status formatDisk(std::shared_ptr<BlockDevice> disk, const FormatSettings& settings, ProgressListener& listener);
