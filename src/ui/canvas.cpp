// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/canvas.h"

#include "core/text.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr uint32_t OPAQUE = 256;

// Mixes two colors. Red and blue are calculated together, as there are eight free bits between them.
Color mix(Color background, Color foreground, uint32_t opacity)
{
    constexpr uint32_t RED_BLUE = 0xFF00FF;
    constexpr uint32_t GREEN = 0x00FF00;

    const uint32_t transparency = OPAQUE - opacity;
    const uint32_t redBlue = ((background & RED_BLUE) * transparency + (foreground & RED_BLUE) * opacity) >> 8;
    const uint32_t green = ((background & GREEN) * transparency + (foreground & GREEN) * opacity) >> 8;
    return (redBlue & RED_BLUE) | (green & GREEN);
}

} // namespace

void Canvas::fill(const Rect& area, Color color)
{
    const int left = std::max(area.x, 0);
    const int right = std::min(area.right(), WIDTH);
    if (left >= right)
        return;

    for (int y = std::max(area.y, 0); y < std::min(area.bottom(), HEIGHT); ++y)
        std::fill_n(&pixels_[size_t(y) * WIDTH + left], right - left, color);
}

void Canvas::drawFrame(const Rect& area, Color color)
{
    fill({area.x, area.y, area.width, 1}, color);
    fill({area.x, area.bottom() - 1, area.width, 1}, color);
    fill({area.x, area.y, 1, area.height}, color);
    fill({area.right() - 1, area.y, 1, area.height}, color);
}

void Canvas::drawDisc(int centerX, int centerY, int radius, Color color)
{
    for (int y = -radius; y <= radius; ++y) {
        for (int x = -radius; x <= radius; ++x) {
            const float distanceInside = float(radius) + 0.5f - std::sqrt(float(x * x + y * y));
            const float coverage = std::clamp(distanceInside, 0.0f, 1.0f);
            blendPixel(centerX + x, centerY + y, color, uint32_t(coverage * OPAQUE));
        }
    }
}

void Canvas::drawPicture(int x, int y, const char* picture, int width, int height, Color (*colorOf)(char))
{
    for (int i = 0; i < width * height; ++i) {
        if (picture[i] != ' ')
            blendPixel(x + i % width, y + i / width, colorOf(picture[i]), OPAQUE);
    }
}

void Canvas::drawImage(int x, int y, const uint32_t* image, int width, int height)
{
    constexpr uint32_t COLOR = 0xFFFFFF;
    for (int i = 0; i < width * height; ++i) {
        const uint32_t opacity = image[i] >> 24;
        blendPixel(x + i % width, y + i / width, image[i] & COLOR, opacity + opacity / 128); // 255 becomes OPAQUE
    }
}

void Canvas::drawText(const Font& font, const Rect& area, Color color, const std::string& utf8, Align align)
{
    int x = area.x;
    if (align != Align::Left) {
        const int unused = area.width - font.widthOf(utf8);
        x += align == Align::Right ? unused : unused / 2;
    }

    const int y = area.y + (area.height - font.lineHeight) / 2;
    for (size_t position = 0; position < utf8.size() && x <= clip_.right();) {
        const Glyph& glyph = font.glyphFor(text::nextCharacter(utf8, position));
        drawGlyph(font, glyph, x, y, color);
        x += glyph.advance;
    }
}

void Canvas::drawScrolledText(const Font& font, const Rect& area, Color color, const std::string& utf8, int scroll)
{
    clip_ = area;
    drawText(font, {area.x - scroll, area.y, area.width, area.height}, color, utf8);
    clip_ = AREA;
}

void Canvas::drawGlyph(const Font& font, const Glyph& glyph, int x, int y, Color color)
{
    constexpr uint32_t OPACITY_PER_LEVEL = 17; // 15 levels
    const int left = x + glyph.left;
    if (left >= clip_.right() || left + glyph.width <= clip_.x)
        return;

    const uint8_t* row = font.coverage + glyph.coverageStart;
    const int bytesPerRow = (glyph.width + 1) / 2;
    for (int glyphY = 0; glyphY < glyph.height; ++glyphY, row += bytesPerRow) {
        for (int glyphX = 0; glyphX < glyph.width; ++glyphX) {
            const uint8_t pair = row[glyphX / 2];
            const uint32_t level = glyphX % 2 == 0 ? pair >> 4 : pair & 0x0F;
            if (level != 0)
                blendPixel(left + glyphX, y + glyph.top + glyphY, color, level * OPACITY_PER_LEVEL + 1);
        }
    }
}

void Canvas::blendPixel(int x, int y, Color color, uint32_t opacity)
{
    if (x < clip_.x || x >= clip_.right() || y < clip_.y || y >= clip_.bottom())
        return;

    uint32_t& pixel = pixels_[size_t(y) * WIDTH + x];
    pixel = opacity == OPAQUE ? color : mix(pixel, color, opacity);
}

void Canvas::darken()
{
    constexpr uint32_t LOWER_SEVEN_BITS = 0x7F7F7F;
    for (uint32_t& pixel : pixels_)
        pixel = (pixel >> 1) & LOWER_SEVEN_BITS;
}

std::vector<uint32_t> Canvas::copyOf(const Rect& area) const
{
    std::vector<uint32_t> copy;
    copy.reserve(size_t(area.width) * area.height);
    for (int y = area.y; y < area.bottom(); ++y) {
        const uint32_t* row = &pixels_[size_t(y) * WIDTH + area.x];
        copy.insert(copy.end(), row, row + area.width);
    }

    return copy;
}

void Canvas::restore(const Rect& area, const std::vector<uint32_t>& copy)
{
    for (int y = 0; y < area.height; ++y)
        std::copy_n(&copy[size_t(y) * area.width], area.width, &pixels_[size_t(area.y + y) * WIDTH + area.x]);
}
