// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/drive.h"
#include "ui/screen.h"

#include <string>

// Whether a file is a text by its name. Others can still be tried.
bool hasTextName(const std::string& fileName);

// Shows a text file on the whole screen, and lets the user change it line by line if the drive allows that.
// Returns whether something on the drive may have changed, even if saving has failed.
bool editTextFile(Screen& screen, const Drive& drive, const std::string& path);
