// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/font.h"

#include "core/text.h"

#include <algorithm>

const Glyph& Font::glyphFor(char32_t character) const
{
    if (character >= U' ' && character <= U'~') // the tab comes first, and then all of these
        return glyphs[character - U' ' + 1];

    const Glyph* const end = glyphs + glyphCount;
    const Glyph* const found = std::lower_bound(
        glyphs, end, character, [](const Glyph& glyph, char32_t wanted) { return glyph.character < wanted; });
    if (found != end && found->character == character)
        return *found;

    return end[-1]; // the replacement character has the highest number
}

bool Font::canShow(const std::string& utf8) const
{
    const Glyph* const replacement = &glyphFor(text::REPLACEMENT_CHARACTER);
    for (size_t position = 0; position < utf8.size();) {
        if (&glyphFor(text::nextCharacter(utf8, position)) == replacement)
            return false;
    }

    return true;
}

int Font::widthOf(const std::string& utf8) const
{
    int width = 0;
    for (size_t position = 0; position < utf8.size();)
        width += glyphFor(text::nextCharacter(utf8, position)).advance;

    return width;
}
