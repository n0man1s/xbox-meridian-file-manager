// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/volume.h"

// Files and folders on the Xbox's own hard drive that the console needs, or that nobody can bring back.
// docs/MANUAL.md explains them, and the credits in README.md name the sources of these lists.

// Whether the console starts from this partition of the hard drive. That is C:, and the real C: of
// soft-mods which show the contents of a file as C: and keep the real one as another partition.
// A larger partition with a copy of Microsoft's dashboard is neither.
bool isSystemDrive(Volume& partition);

// Why the user has to be warned before an item is deleted, moved, renamed, replaced or edited: a short text without
// a period at the end. Null if there is no reason. That goes for critical items, everything that belongs to them,
// and folders with a critical item inside.
const char* findCriticalReason(Volume& partition, bool isOnSystemDrive, const std::string& path);

// Why the user has to be warned before a text file on any drive is edited, and what a mistake can do. Null if there is
// no reason. This goes by the name alone, because the file may be on its way to where an Xbox reads it.
const char* findStartFileReason(const std::string& fileName);
