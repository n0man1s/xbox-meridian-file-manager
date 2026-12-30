// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>

struct Glyph {
    uint16_t character;
    uint32_t coverageStart; // index of the first byte in Font::coverage
    int8_t left;            // where the picture starts, from the pen position
    int8_t top;             // ... and from the top of the line
    uint8_t width;
    uint8_t height;
    uint8_t advance;        // how far the pen moves
};

// A set of ready-made glyph pictures, produced by tools/bake_font.py.
struct Font {
    const Glyph* glyphs; // sorted by character: the tab, all of ASCII, and what follows after that
    uint32_t glyphCount;
    const uint8_t* coverage; // 4 bits per pixel, every row starts with a new byte
    int lineHeight;

    // Characters that the font lacks are shown as a question mark in a diamond.
    const Glyph& glyphFor(char32_t character) const;

    // Whether it has all characters of a text.
    bool canShow(const std::string& utf8) const;

    int widthOf(const std::string& utf8) const;
};

extern const Font BODY_FONT;
extern const Font TITLE_FONT;
