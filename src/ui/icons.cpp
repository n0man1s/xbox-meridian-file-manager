// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/icons.h"

#include "ui/theme.h"

#include <iterator>

namespace {

constexpr int ICON_HEIGHT = 12;

constexpr char DRIVE[] =
    "                "
    "                "
    "  gggggggggggg  "
    " gGGGGGGGGGGGGg "
    "gGGGGGGGGGGGGGGg"
    "gggggggggggggggg"
    "gddddddddddddddg"
    "gddddddddddLddLg"
    "gddddddddddddddg"
    "gggggggggggggggg"
    "                "
    "                ";

constexpr char PARENT_FOLDER[] =
    "                "
    " yyyyy          "
    "yYYYYYy         "
    "yYYYYYYyyyyyyyy "
    "yYYYYYYYwYYYYYYy"
    "yYYYYYYwwwYYYYYy"
    "yYYYYYwwwwwYYYYy"
    "yYYYYYYYwYYYYYYy"
    "yYYYYYYYwYYYYYYy"
    "yYYYYYYYYYYYYYYy"
    "yyyyyyyyyyyyyyyy"
    "                ";

constexpr char FOLDER[] =
    "                "
    " yyyyy          "
    "yYYYYYy         "
    "yYYYYYYyyyyyyyy "
    "yYYYYYYYYYYYYYYy"
    "yYYYYYYYYYYYYYYy"
    "yYYYYYYYYYYYYYYy"
    "yYYYYYYYYYYYYYYy"
    "yYYYYYYYYYYYYYYy"
    "yYYYYYYYYYYYYYYy"
    "yyyyyyyyyyyyyyyy"
    "                ";

constexpr char FILE_SHEET[] =
    "   gggggggg     "
    "   gwwwwwwgg    "
    "   gwwwwwwgGg   "
    "   gwwwwwwgggg  "
    "   gwwwwwwwwwg  "
    "   gwGGGGGGGwg  "
    "   gwwwwwwwwwg  "
    "   gwGGGGGGGwg  "
    "   gwwwwwwwwwg  "
    "   gwGGGGGwwwg  "
    "   gwwwwwwwwwg  "
    "   ggggggggggg  ";

constexpr char PROGRAM[] =
    "                "
    " gggggggggggggg "
    " gLLLLLLLLLLLLg "
    " gddddddddddddg "
    " gddLLddddLLddg "
    " gdddLLddLLdddg "
    " gddddLLLLddddg "
    " gddddLLLLddddg "
    " gdddLLddLLdddg "
    " gddLLddddLLddg "
    " gggggggggggggg "
    "                ";

Color colorOf(char code)
{
    switch (code) {
    case 'g': return 0x7F8AA6;
    case 'G': return 0xC3CBDD;
    case 'd': return 0x202B4C;
    case 'L': return theme::ACCENT;
    case 'y': return 0x7A5410;
    case 'Y': return 0xE8BC4A;
    default:  return 0xFFFFFF;
    }
}

const char* pictureOf(Icon icon)
{
    switch (icon) {
    case Icon::Drive:        return DRIVE;
    case Icon::ParentFolder: return PARENT_FOLDER;
    case Icon::Folder:       return FOLDER;
    case Icon::Program:      return PROGRAM;
    case Icon::File:         break;
    }

    return FILE_SHEET;
}

} // namespace

void drawIcon(Canvas& canvas, const Rect& area, Icon icon)
{
    canvas.drawPicture(area.x, area.y + (area.height - ICON_HEIGHT) / 2, pictureOf(icon), ICON_WIDTH, ICON_HEIGHT,
                       colorOf);
}

void drawSpinner(Canvas& canvas, const Rect& area, uint32_t step)
{
    struct Dot {
        int x;
        int y;
    };

    constexpr Dot CLOCKWISE[] = {{0, -6}, {4, -4}, {6, 0}, {4, 4}, {0, 6}, {-4, 4}, {-6, 0}, {-4, -4}};
    constexpr uint32_t DOT_COUNT = std::size(CLOCKWISE);
    constexpr Color FADING[DOT_COUNT] = {0xFFFFFF, 0xFBE7B5, theme::ACCENT, 0xBFA669,
                                         0x95855F, 0x6A6A6C, 0x465485,      theme::BORDER};

    const int centerX = area.x + ICON_WIDTH / 2;
    const int centerY = area.y + area.height / 2;
    for (uint32_t age = 0; age < DOT_COUNT; ++age) {
        const Dot& dot = CLOCKWISE[(step - age) % DOT_COUNT];
        canvas.drawDisc(centerX + dot.x, centerY + dot.y, age < 3 ? 2 : 1, FADING[age]);
    }
}
