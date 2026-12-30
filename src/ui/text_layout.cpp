// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/text_layout.h"

#include "core/name_rules.h"
#include "core/text.h"

#include <algorithm>
#include <cstdio>

namespace {

const std::string ELLIPSIS = "\u2026";

// The longest start of `utf8` that fits into `width`.
std::string longestStart(const Font& font, const std::string& utf8, int width)
{
    size_t end = 0;
    for (size_t position = 0; position < utf8.size(); end = position) {
        width -= font.glyphFor(text::nextCharacter(utf8, position)).advance;
        if (width < 0)
            break;
    }

    return utf8.substr(0, end);
}

} // namespace

std::string fitText(const Font& font, const std::string& text, int width)
{
    return font.widthOf(text) <= width ? text : longestStart(font, text, width - font.widthOf(ELLIPSIS)) + ELLIPSIS;
}

std::string fitName(const Font& font, const std::string& name, int width)
{
    if (font.widthOf(name) <= width)
        return name;

    std::string ending = ELLIPSIS;
    if (const size_t extension = extensionStart(name); extension < name.size())
        ending += name.substr(extension + 1); // without the dot, which would look like a part of the ellipsis

    return longestStart(font, name, width - font.widthOf(ending)) + ending;
}

std::string fitPath(const Font& font, const std::string& path, int width)
{
    int remaining = font.widthOf(path);
    if (remaining <= width)
        return path;

    size_t start = 0;
    while (start < path.size() && remaining + font.widthOf(ELLIPSIS) > width)
        remaining -= font.glyphFor(text::nextCharacter(path, start)).advance;

    return ELLIPSIS + path.substr(start);
}

std::vector<std::string> wrapText(const Font& font, const std::string& text, int width)
{
    std::vector<std::string> lines(1);
    size_t position = 0;
    while (position < text.size()) {
        if (text[position] == '\n') {
            lines.emplace_back();
            ++position;
            continue;
        }

        const size_t wordEnd = std::min(text.find_first_of(" \n", position + 1), text.size());
        std::string word = text.substr(position, wordEnd - position);
        position = wordEnd;

        if (font.widthOf(lines.back() + word) > width) {
            if (!lines.back().empty())
                lines.emplace_back();

            if (word.front() == ' ')
                word.erase(0, 1);
        }

        while (font.widthOf(word) > width) {
            lines.back() = longestStart(font, word, width);
            word.erase(0, std::max<size_t>(lines.back().size(), 1));
            lines.emplace_back();
        }

        lines.back() += word;
    }

    return lines;
}

std::string displayPath(const std::string& driveName, const std::string& path)
{
    std::string result = driveName + path;
    std::replace(result.begin(), result.end(), '/', '\\');
    return result;
}

std::string inQuotes(const std::string& name)
{
    return "\u201C" + name + "\u201D";
}

std::string formatBytes(uint64_t bytes)
{
    constexpr const char* UNITS[] = {"KB", "MB", "GB", "TB"};

    if (bytes < 1024)
        return std::to_string(unsigned(bytes)) + " B";

    // Counts tenths, so that no floating point is needed.
    uint64_t tenths = bytes * 10 / 1024;
    size_t unit = 0;
    while (tenths >= 10240 && unit + 1 < std::size(UNITS)) {
        tenths /= 1024;
        ++unit;
    }

    std::string text = std::to_string(unsigned(tenths / 10));
    if (tenths < 1000)
        text += "." + std::to_string(unsigned(tenths % 10));

    return text + " " + UNITS[unit];
}

std::string formatDateTime(const DateTime& time)
{
    if (!time.isKnown())
        return {};

    char text[32];
    std::snprintf(text, sizeof text, "%04u-%02u-%02u %02u:%02u", unsigned(time.year), unsigned(time.month),
                  unsigned(time.day), unsigned(time.hour), unsigned(time.minute));
    return text;
}

std::string formatDuration(uint32_t seconds)
{
    char text[24];
    const unsigned hours = seconds / 3600;
    const unsigned minutes = seconds / 60 % 60;
    if (hours > 0)
        std::snprintf(text, sizeof text, "%u:%02u:%02u", hours, minutes, unsigned(seconds % 60));
    else
        std::snprintf(text, sizeof text, "%u:%02u", minutes, unsigned(seconds % 60));

    return text;
}

std::string formatCount(uint32_t count, const char* singular, const char* plural)
{
    return std::to_string(count) + " " + (count == 1 ? singular : plural);
}
