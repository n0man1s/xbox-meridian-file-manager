// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests which mode the television gets, and what arrives there, with the real code for the Xbox and a simulated kernel.

#include "xbox/television.h"

#include "check.h"

#include <hal/video.h>
#include <xboxkrnl/xboxkrnl.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

namespace {

using Picture = std::vector<uint32_t>;

struct Mode {
    ULONG number; // that the kernel tells. 0: it does not know
    int width;
    int height;
};

constexpr Mode MODE_480I_640 = {0x0801010D, 640, 480};
constexpr Mode MODE_480I_WIDESCREEN = {0x1802020E, 720, 480};
constexpr Mode MODE_576I = {0x48060617, 720, 576};
constexpr Mode MODE_480P_640 = {0x88070701, 640, 480}; // the choice of nxdk for 640x480
constexpr Mode MODE_480P_720 = {0x88080801, 720, 480};
constexpr Mode MODE_480P_704 = {0x88110F01, 640, 480}; // has 704 columns, but only 640 of them are visible
constexpr Mode MODE_720P = {0x880B0A02, 1280, 720};
constexpr Mode MODE_1080I = {0x880E0C03, 1920, 1080};

struct SimulatedConsole {
    Mode mode; // that the dashboard has left behind, and later the one of the program
    int modeChanges = 0;
    uint8_t registerIndex = 0;
    uint8_t registers[256] = {};
    Picture screen;
    bool switchesOnAgain = false; // after the cable has been pulled out and put back
    bool isDrawing = false; // between the wait for a new frame and the flush
    bool isMissingInList = false; // whether nxdk knows no mode of 640x480 for the cable
};

SimulatedConsole console;

void startConsole(const Mode& mode)
{
    console = {};
    console.mode = mode;

    const int last = (mode.height == 1080 ? 540 : mode.height) - 1; // the 1080i mode counts half of them
    const int columns = mode.number == MODE_480P_704.number ? 704 : mode.width;

    console.registers[0x01] = uint8_t(columns / 8 - 1);
    console.registers[0x12] = uint8_t(last);
    console.registers[0x07] = uint8_t(0xBD | (last & 0x100) >> 7
                                      | (last & 0x200) >> 3); // the other bits have another meaning
}

void setMode(const Mode& mode)
{
    if (mode.number != console.mode.number)
        ++console.modeChanges;

    console.mode = mode;
    console.screen.assign(size_t(mode.width) * mode.height, 0);
}

void drawNoise(Canvas& canvas, const Rect& area, std::mt19937& random)
{
    for (int y = area.y; y < area.bottom(); ++y)
        for (int x = area.x; x < area.right(); ++x)
            canvas.fill({x, y, 1, 1}, random() & 0xFFFFFF);
}

// The same calculation as in the program, but for one part of a color at a time.
uint32_t averageOf(uint32_t a, uint32_t b)
{
    uint32_t result = 0;
    for (int shift = 0; shift < 32; shift += 8)
        result |= ((a >> shift & 0xFF) + (b >> shift & 0xFF)) / 2 << shift;

    return result;
}

// Two neighboring pixels of the canvas whose average belongs to a pixel of the picture, or twice the same one.
struct Pair {
    int first;
    int second;
};

std::vector<Pair> pairsFor(int pictureSize, int canvasSize)
{
    std::vector<Pair> pairs;
    for (int i = 0; i < pictureSize; ++i) {
        const double middle = (i + 0.5) * canvasSize / pictureSize - 0.5;
        const double nearestHalf = std::clamp(std::floor(middle * 2 + 0.5) / 2, 0.0, canvasSize - 1.0);
        pairs.push_back({int(std::floor(nearestHalf)), int(std::ceil(nearestHalf))});
    }

    return pairs;
}

// What the television has to show, worked out pixel by pixel from everything that has been shown before.
struct ExpectedPicture {
    std::vector<Pair> columns = pairsFor(console.mode.width, Canvas::WIDTH);
    std::vector<Pair> rows = pairsFor(console.mode.height, Canvas::HEIGHT);
    Picture shown = Picture(size_t(Canvas::WIDTH) * Canvas::HEIGHT);

    void show(const Canvas& canvas, const Rect& area)
    {
        for (int y = area.y; y < area.bottom(); ++y)
            for (int x = area.x; x < area.right(); ++x)
                shown[y * Canvas::WIDTH + x] = canvas.pixels()[y * Canvas::WIDTH + x];
    }

    uint32_t pixel(size_t column, size_t row) const
    {
        const auto widened = [&](int y) {
            const uint32_t* pixels = &shown[y * Canvas::WIDTH];
            return averageOf(pixels[columns[column].first], pixels[columns[column].second]);
        };

        return averageOf(widened(rows[row].first), widened(rows[row].second));
    }

    bool dependsOn(const Rect& area, size_t column, size_t row) const
    {
        return columns[column].second >= area.x && columns[column].first < area.right() && rows[row].second >= area.y
            && rows[row].first < area.bottom();
    }
};

// Shows the area and checks every pixel. `changed` is the part of it that differs from before: nothing else may be
// written.
void showAndCheck(Television& television, ExpectedPicture& expected, const Canvas& canvas, const Rect& area,
                  const Rect& changed)
{
    constexpr uint32_t UNTOUCHED = 0xFFFFFFFF; // never in the canvas, whose colors have 24 bits
    const Picture before = console.screen;
    std::fill(console.screen.begin(), console.screen.end(), UNTOUCHED);

    television.show(canvas, area);
    expected.show(canvas, area);
    CHECK(!console.isDrawing);

    size_t i = 0;
    for (size_t row = 0; row < expected.rows.size(); ++row) {
        const bool isRowChanged = changed.width > 0
                               && expected.dependsOn({0, changed.y, Canvas::WIDTH, changed.height}, 0, row);
        for (size_t column = 0; column < expected.columns.size(); ++column, ++i) {
            if (console.screen[i] == UNTOUCHED)
                console.screen[i] = before[i];
            else
                CHECK(isRowChanged && expected.dependsOn(area, column, row));

            CHECK(console.screen[i] == expected.pixel(column, row));
        }
    }
}

void testUnusableMode(const Mode& mode, bool isMissingInList = false)
{
    startConsole(mode);
    console.isMissingInList = isMissingInList;
    Television television;
    CHECK(console.modeChanges == 1);
    CHECK(console.mode.width == 640 && console.mode.height == 480);

    ExpectedPicture expected;
    Canvas canvas;
    std::mt19937 random(1);
    drawNoise(canvas, Canvas::AREA, random);
    showAndCheck(television, expected, canvas, Canvas::AREA, Canvas::AREA);
}

void testPicture(const Mode& mode)
{
    startConsole(mode);
    Television television;
    CHECK(console.modeChanges == 0);
    CHECK(console.switchesOnAgain);
    CHECK(console.screen.size() == size_t(mode.width) * mode.height);

    ExpectedPicture expected;
    Canvas canvas;
    std::mt19937 random(1);

    showAndCheck(television, expected, canvas, Canvas::AREA, {}); // both are black
    drawNoise(canvas, Canvas::AREA, random);
    showAndCheck(television, expected, canvas, Canvas::AREA, Canvas::AREA);
    showAndCheck(television, expected, canvas, Canvas::AREA, {});

    // A change right beside the area that is shown.
    drawNoise(canvas, {100, 100, 50, 50}, random);
    showAndCheck(television, expected, canvas, {150, 90, 50, 70}, {});
    showAndCheck(television, expected, canvas, Canvas::AREA, {100, 100, 50, 50});

    std::vector<Rect> areas = {{0, 0, 1, 1}, {639, 479, 1, 1}, {639, 0, 1, 480}, {0, 479, 640, 1}, {1, 1, 638, 478}};
    while (areas.size() < 10) {
        const int x = random() % Canvas::WIDTH;
        const int y = random() % Canvas::HEIGHT;
        areas.push_back({x, y, int(1 + random() % (Canvas::WIDTH - x)), int(1 + random() % (Canvas::HEIGHT - y))});
    }

    for (const Rect& area : areas) {
        drawNoise(canvas, area, random);
        showAndCheck(television, expected, canvas, area, area);

        // A change in the whole canvas, but only a part of it is shown.
        drawNoise(canvas, {area.x, 200, 10, 3}, random);
        showAndCheck(television, expected, canvas, {area.x, 201, 1, 1}, {area.x, 201, 1, 1});
        showAndCheck(television, expected, canvas, Canvas::AREA, {0, 200, 640, 3});
    }
}

} // namespace

// ---- The functions of the kernel and of nxdk --------------------------------

void AvSendTVEncoderOption(PVOID, ULONG option, ULONG, ULONG* result)
{
    CHECK(option == 13); // asks for the current mode

    if (console.mode.number != 0)
        *result = console.mode.number;
}

unsigned char& simulatedVideoRegister(unsigned address)
{
    CHECK(address == 0x6013D4 || address == 0x6013D5);
    return address == 0x6013D4 ? console.registerIndex : console.registers[console.registerIndex];
}

extern "C" void XVideoInit(DWORD mode, int width, int height, int bitsPerPixel)
{
    CHECK(bitsPerPixel == 32);
    setMode({mode, width, height});
}

DWORD XVideoGetEncoderSettings()
{
    console.switchesOnAgain = true;
    return 0;
}

BOOL XVideoSetMode(int width, int height, int bitsPerPixel, int)
{
    CHECK(width == 640 && height == 480 && bitsPerPixel == 32);

    if (console.isMissingInList)
        return false;

    setMode(MODE_480P_640);
    return true;
}

unsigned char* XVideoGetFB()
{
    CHECK(console.isDrawing);
    return reinterpret_cast<unsigned char*>(console.screen.data());
}

void XVideoWaitForVBlank()
{
    console.isDrawing = true;
}

void XVideoFlushFB()
{
    console.isDrawing = false;
}

int main()
{
    testUnusableMode({0, 720, 480}); // the kernel does not tell the mode
    testUnusableMode({0, 720, 480}, true);
    testUnusableMode({0x0F010101, 640, 480}); // all outputs are off
    testUnusableMode({0x04010101, 320, 480}); // smaller than the canvas
    testUnusableMode({0x04010101, 640, 240});
    testUnusableMode({0x04010101, 2048, 480}); // larger than any picture of the Xbox

    for (const Mode& mode :
         {MODE_480I_640, MODE_480I_WIDESCREEN, MODE_576I, MODE_480P_720, MODE_480P_704, MODE_720P, MODE_1080I})
        testPicture(mode);

    return 0;
}
