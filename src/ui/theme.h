// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/canvas.h"

namespace theme {

// Midnight blue with lines and highlights in pale gold, like an old star chart.
constexpr Color BACKGROUND = 0x0B1530;
constexpr Color PANEL = 0x111E42;
constexpr Color PANEL_HEADER = 0x1A2A57;
constexpr Color ACTIVE_HEADER = 0x2A3F82;
constexpr Color DIALOG = 0x16254D;
constexpr Color BORDER = 0x3A4E85;
constexpr Color ACCENT = 0xE6C77D;

constexpr Color CURSOR = ACCENT;
constexpr Color INACTIVE_CURSOR = 0x223464;
constexpr Color TRACK = 0x081024;
constexpr Color LABEL = 0x081024;

constexpr Color TEXT = 0xEDF0F8;
constexpr Color FAINT_TEXT = 0x9FADD1;
constexpr Color DISABLED_TEXT = 0x64739F;
constexpr Color MARKED_TEXT = 0xFFC83D;
constexpr Color ACTIVE_HEADER_TEXT = 0xF3DDA6;
constexpr Color LABEL_TEXT = 0xEBD08E;

// The cursor is bright, so what is written on it has to be dark.
constexpr Color CURSOR_TEXT = BACKGROUND;
constexpr Color CURSOR_MARKED_TEXT = 0x8A2F00;

// Televisions cut off the edges of the picture. Nothing important goes outside of this area.
constexpr Rect SAFE_AREA = {32, 24, Canvas::WIDTH - 2 * 32, Canvas::HEIGHT - 2 * 24};

constexpr int ROW_HEIGHT = 22;
constexpr int PADDING = 8;

// The line at the bottom of the screen that says what the buttons do. DriveNotice covers its right part.
constexpr int HINTS_HEIGHT = 24;
constexpr Rect HINTS_AREA = {SAFE_AREA.x + PADDING, SAFE_AREA.bottom() - HINTS_HEIGHT, SAFE_AREA.width - PADDING,
                             HINTS_HEIGHT};

} // namespace theme
