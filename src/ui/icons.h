// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/canvas.h"

enum class Icon : uint8_t { Drive, ParentFolder, Folder, File, Program };

constexpr int ICON_WIDTH = 16;

// These draw at the left edge of `area`, in its vertical middle.
void drawIcon(Canvas& canvas, const Rect& area, Icon icon);

// Is as wide as an icon and a little taller. Turns when `step` grows by one after every interval.
constexpr uint32_t SPINNER_INTERVAL_MS = 100;
void drawSpinner(Canvas& canvas, const Rect& area, uint32_t step);
