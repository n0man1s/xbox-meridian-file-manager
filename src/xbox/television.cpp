// SPDX-License-Identifier: GPL-3.0-or-later
#include "xbox/television.h"

#include <hal/video.h>
#include <xboxkrnl/xboxkrnl.h>

#include <algorithm>
#include <cstring>

// This is how nxdk's XVideoSetMode() switches to a mode of its list. nxdk does not declare it. Without XVideoSetMode(),
// nxdk's debugPrint() does not know the size of the picture and shows nothing.
extern "C" void XVideoInit(DWORD mode, int width, int height, int bitsPerPixel);

namespace {

constexpr int BITS_PER_PIXEL = 32;
constexpr DWORD MODE_640X480 = 0x04010101; // one of nxdk's list, for the most common cable
constexpr int LARGEST_WIDTH = 1920;
constexpr int LARGEST_HEIGHT = 1080;

struct Mode {
    ULONG number = 0; // for the kernel. 0: not known
    int width = 0;
    int height = 0;
};

// Reads one of the registers that the graphics chip has in common with every VGA card.
uint8_t readCrtc(uint8_t index)
{
    VIDEOREG8(0x006013D4) = index;
    return VIDEOREG8(0x006013D5);
}

Mode currentMode()
{
    constexpr ULONG QUERY_MODE = 13;
    constexpr uint8_t LAST_COLUMN = 0x01; // in steps of 8 pixels
    constexpr uint8_t LAST_ROW = 0x12;
    constexpr uint8_t OVERFLOW = 0x07; // bits 1 and 6 are the bits 8 and 9 of the last row

    Mode mode;
    AvSendTVEncoderOption(reinterpret_cast<PVOID>(VIDEO_BASE), QUERY_MODE, 0, &mode.number);
    mode.width = (readCrtc(LAST_COLUMN) + 1) * 8;
    const int overflow = readCrtc(OVERFLOW);
    mode.height = (readCrtc(LAST_ROW) | (overflow & 0x02) << 7 | (overflow & 0x40) << 3) + 1;

    // The 1080i mode sends half of the rows at a time, and only counts those.
    if (mode.height == LARGEST_HEIGHT / 2)
        mode.height = LARGEST_HEIGHT;

    // A rare 480p mode with narrow pixels reads 704 columns, but only the first 640 are visible.
    if (mode.width == 704)
        mode.width = 640;

    return mode;
}

bool isUsable(const Mode& mode)
{
    constexpr ULONG ALL_OUTPUTS_OFF = 0x0F000000;
    return mode.number != 0 && (mode.number & ALL_OUTPUTS_OFF) != ALL_OUTPUTS_OFF && mode.width >= Canvas::WIDTH
        && mode.width <= LARGEST_WIDTH && mode.height >= Canvas::HEIGHT && mode.height <= LARGEST_HEIGHT;
}

// Spreads the pixels of the canvas evenly over the picture, for one of the two directions. See Television::columns_.
std::vector<uint16_t> placesOnCanvas(int pictureSize, int canvasSize)
{
    std::vector<uint16_t> places(pictureSize);
    for (int i = 0; i < pictureSize; ++i) {
        // The middle of pixel i is at (i + 1/2) * canvasSize / pictureSize - 1/2. This is twice that, rounded.
        // The first places can be slightly negative. The division makes them 0.
        const int place = (2 * (2 * i + 1) * canvasSize - pictureSize) / (2 * pictureSize);
        places[i] = uint16_t(std::min(place, 2 * (canvasSize - 1)));
    }

    return places;
}

// The first column of the picture that needs the column `canvasColumn` of the canvas, or a later one.
int firstNeeding(int canvasColumn, const std::vector<uint16_t>& places)
{
    return int(std::lower_bound(places.begin(), places.end(), 2 * canvasColumn - 1) - places.begin());
}

// The first column of the picture that needs no column of the canvas before `canvasColumn`.
int firstBehind(int canvasColumn, const std::vector<uint16_t>& places)
{
    return int(std::lower_bound(places.begin(), places.end(), 2 * canvasColumn) - places.begin());
}

// The color in the middle between two others: what both have in common, and half of the difference.
uint32_t average(uint32_t a, uint32_t b)
{
    return (a & b) + ((a ^ b) >> 1 & 0x7F7F7F7F);
}

} // namespace

Television::Television() : shown_(size_t(Canvas::WIDTH) * Canvas::HEIGHT) // black, like every new frame buffer of nxdk
{
    Mode mode = currentMode();
    if (isUsable(mode)) {
        XVideoInit(mode.number, mode.width, mode.height, BITS_PER_PIXEL);

        // Or else the kernel leaves the picture off after the cable has been pulled out and put back.
        XVideoGetEncoderSettings();
    } else {
        mode.width = Canvas::WIDTH;
        mode.height = Canvas::HEIGHT;
        // nxdk's list of modes has no 640x480 for some cables, such as VGA on a European console.
        if (!XVideoSetMode(mode.width, mode.height, BITS_PER_PIXEL, REFRESH_DEFAULT))
            XVideoInit(MODE_640X480, mode.width, mode.height, BITS_PER_PIXEL);
    }

    columns_ = placesOnCanvas(mode.width, Canvas::WIDTH);
    rows_ = placesOnCanvas(mode.height, Canvas::HEIGHT);

    for (WideRow& wide : wideRows_)
        wide.pixels.resize(mode.width);
}

void Television::show(const Canvas& canvas, const Rect& area)
{
    // Looks for the rows with a change first, because the picture can have many more pixels than the canvas.
    bool isChanged[Canvas::HEIGHT] = {};
    for (int y = area.y; y < area.bottom(); ++y) {
        const size_t start = size_t(y) * Canvas::WIDTH + area.x;
        const size_t bytes = size_t(area.width) * sizeof(uint32_t);
        isChanged[y] = std::memcmp(canvas.pixels() + start, &shown_[start], bytes) != 0;
        if (isChanged[y])
            std::memcpy(&shown_[start], canvas.pixels() + start, bytes);
    }

    for (WideRow& wide : wideRows_)
        wide.canvasRow = NONE;

    // Goes from the top to the bottom, like the television does. The picture is not torn as long as this is the faster
    // one.
    waitForNextFrame();
    const int firstColumn = firstNeeding(area.x, columns_);
    const int endColumn = firstBehind(area.right(), columns_);
    for (int row = 0; row < int(rows_.size()); ++row) {
        if (isChanged[rows_[row] / 2] || isChanged[(rows_[row] + 1) / 2])
            drawRow(row, firstColumn, endColumn);
    }

    XVideoFlushFB();
}

void Television::drawRow(int row, int firstColumn, int endColumn)
{
    const uint32_t* upper = widenedRow(rows_[row] / 2, firstColumn, endColumn);
    const uint32_t* lower = widenedRow((rows_[row] + 1) / 2, firstColumn, endColumn); // the same or the next one
    uint32_t* target = reinterpret_cast<uint32_t*>(XVideoGetFB()) + row * columns_.size() + firstColumn;
    const int count = endColumn - firstColumn;
    if (upper == lower) {
        std::memcpy(target, upper, size_t(count) * sizeof(uint32_t));
    } else {
        for (int i = 0; i < count; ++i)
            target[i] = average(upper[i], lower[i]);
    }
}

// The result starts with the first column and stays the same until the row after the next one is widened.
const uint32_t* Television::widenedRow(int canvasRow, int firstColumn, int endColumn)
{
    WideRow& wide = wideRows_[canvasRow % 2];
    if (wide.canvasRow != canvasRow) {
        wide.canvasRow = canvasRow;
        const uint32_t* pixels = &shown_[size_t(canvasRow) * Canvas::WIDTH];
        uint32_t* target = wide.pixels.data();
        for (int column = firstColumn; column < endColumn; ++column) {
            const int place = columns_[column];
            *target++ = average(pixels[place / 2], pixels[(place + 1) / 2]);
        }
    }

    return wide.pixels.data();
}

void Television::waitForNextFrame()
{
    XVideoWaitForVBlank();
}
