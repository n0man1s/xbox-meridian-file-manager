// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/drive.h"
#include "ui/screen.h"

// Leads the user through formatting the USB disk that `drive` is on: file system, name, warning,
// progress, result. `drive` has to have a DiskInfo::id.
void formatDrive(Screen& screen, const Drive& drive);
