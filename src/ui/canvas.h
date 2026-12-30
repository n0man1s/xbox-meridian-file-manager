// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/font.h"

#include <cstdint>
#include <string>
#include <vector>

using Color = uint32_t; // 0xRRGGBB, also the pixel format of the screen

struct Rect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    constexpr int right() const { return x + width; }
    constexpr int bottom() const { return y + height; }

    constexpr Rect inset(int horizontal, int vertical) const
    {
        return {x + horizontal, y + vertical, width - 2 * horizontal, height - 2 * vertical};
    }
};

enum class Align : uint8_t { Left, Center, Right };

// The picture that the program draws into before it is copied to the screen.
class Canvas {
public:
    static constexpr int WIDTH = 640;
    static constexpr int HEIGHT = 480;
    static constexpr Rect AREA = {0, 0, WIDTH, HEIGHT};

    Canvas() : pixels_(size_t(WIDTH) * HEIGHT) {}

    const uint32_t* pixels() const { return pixels_.data(); }

    void fill(const Rect& area, Color color);
    void drawFrame(const Rect& area, Color color); // one pixel wide
    void drawDisc(int centerX, int centerY, int radius, Color color);

    // Draws one pixel for each character of `picture`, whose rows are `width` long. Spaces are see-through.
    void drawPicture(int x, int y, const char* picture, int width, int height, Color (*colorOf)(char));

    // Draws a picture with 0xAARRGGBB for each pixel, row by row.
    void drawImage(int x, int y, const uint32_t* image, int width, int height);

    // Draws a line of text in the vertical middle of `area`. Text that is too
    // long runs out of the area, see fitText() and the like in ui/text_layout.h.
    void drawText(const Font& font, const Rect& area, Color color, const std::string& utf8, Align align = Align::Left);

    // Draws the part of a long line that is inside of `area` when the line is moved to the left by `scroll` pixels.
    void drawScrolledText(const Font& font, const Rect& area, Color color, const std::string& utf8, int scroll);

    // Dims the whole picture, to put a dialog in front of it.
    void darken();

    // For something that is in front of the picture for a moment: takes a copy of
    // what it covers, and puts that back. `area` has to be inside the canvas.
    std::vector<uint32_t> copyOf(const Rect& area) const;
    void restore(const Rect& area, const std::vector<uint32_t>& copy);

private:
    void drawGlyph(const Font& font, const Glyph& glyph, int x, int y, Color color);
    void blendPixel(int x, int y, Color color, uint32_t opacity); // 0..256

    std::vector<uint32_t> pixels_;
    Rect clip_ = AREA; // Text and pictures are only drawn inside of it.
};
