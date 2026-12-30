// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/title_image.h"
#include "core/volume.h"

#include <string>

// What an .xbe file says about itself.
struct ProgramInfo {
    bool isProgram = false; // false: the Xbox would not start it, whatever its name is
    std::string title; // empty if it has none
    TitleImage image;
};

// Fails only if the start of the file cannot be read. A program that is damaged elsewhere has no title or no image.
// Only for the storage worker.
Status readProgramInfo(Volume& volume, const std::string& path, ProgramInfo& info);
