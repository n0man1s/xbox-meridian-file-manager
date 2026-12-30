// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/text.h"

#include "ff.h"

#include <algorithm>
#include <iterator>

namespace {

// Windows-1252 differs from Latin-1 only in this range. Zero marks unassigned bytes.
constexpr uint16_t WINDOWS_1252_80_TO_9F[32] = {
    0x20AC, 0,      0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
    0x2039, 0x0152, 0,      0x017D, 0,      0,      0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0,      0x017E, 0x0178,
};

// Unassigned bytes keep their own value, so that every byte survives a round trip.
char32_t decodeWindows1252(uint8_t byte)
{
    if (byte < 0x80 || byte > 0x9F)
        return byte;

    const uint16_t character = WINDOWS_1252_80_TO_9F[byte - 0x80];
    return character ? character : byte;
}

// Returns -1 when the character has no Windows-1252 byte.
int encodeWindows1252(char32_t character)
{
    if (character < 0x80 || (character >= 0xA0 && character <= 0xFF))
        return int(character);
    if (character >= 0x80 && character <= 0x9F)
        return WINDOWS_1252_80_TO_9F[character - 0x80] == 0 ? int(character) : -1;

    const auto* match = std::find(std::begin(WINDOWS_1252_80_TO_9F), std::end(WINDOWS_1252_80_TO_9F), character);
    return match == std::end(WINDOWS_1252_80_TO_9F) ? -1 : int(0x80 + (match - WINDOWS_1252_80_TO_9F));
}

// UTF-16 stores characters from here on as a pair of a high and a low surrogate.
constexpr char32_t FIRST_PAIRED_CHARACTER = 0x10000;

bool isHighSurrogate(uint16_t unit)
{
    return (unit & 0xFC00) == 0xD800;
}

bool isLowSurrogate(uint16_t unit)
{
    return (unit & 0xFC00) == 0xDC00;
}

// Every byte of a character in UTF-8 but the first one.
bool isContinuationByte(char byte)
{
    return (uint8_t(byte) & 0xC0) == 0x80;
}

char toLowerAscii(char character)
{
    return character >= 'A' && character <= 'Z' ? char(character + ('a' - 'A')) : character;
}

bool isDigit(char character)
{
    return character >= '0' && character <= '9';
}

// Compares the numbers that start at both positions and moves past them.
int compareNumbers(const std::string& left, size_t& leftPosition, const std::string& right, size_t& rightPosition)
{
    const auto skipZeros = [](const std::string& value, size_t& position) {
        while (position + 1 < value.size() && value[position] == '0' && isDigit(value[position + 1]))
            ++position;
    };

    const auto digitsEnd = [](const std::string& value, size_t position) {
        while (position < value.size() && isDigit(value[position]))
            ++position;

        return position;
    };

    skipZeros(left, leftPosition);
    skipZeros(right, rightPosition);

    const size_t leftEnd = digitsEnd(left, leftPosition);
    const size_t rightEnd = digitsEnd(right, rightPosition);
    const size_t leftLength = leftEnd - leftPosition;
    const size_t rightLength = rightEnd - rightPosition;

    const int order = leftLength != rightLength
                        ? (leftLength < rightLength ? -1 : 1)
                        : left.compare(leftPosition, leftLength, right, rightPosition, rightLength);

    leftPosition = leftEnd;
    rightPosition = rightEnd;
    return order;
}

} // namespace

namespace text {

char32_t nextCharacter(const std::string& utf8, size_t& position)
{
    const uint8_t first = uint8_t(utf8[position++]);
    if (first < 0x80)
        return first;

    const int extraBytes = first >= 0xF0 ? 3 : first >= 0xE0 ? 2 : first >= 0xC2 ? 1 : 0;
    if (extraBytes == 0 || first > 0xF4)
        return REPLACEMENT_CHARACTER;

    char32_t character = first & (0x3F >> extraBytes);
    for (int i = 0; i < extraBytes; ++i) {
        const size_t at = position + i;
        if (at >= utf8.size() || !isContinuationByte(utf8[at]))
            return REPLACEMENT_CHARACTER;

        character = character << 6 | (uint8_t(utf8[at]) & 0x3F);
    }

    const bool isOverlong = (extraBytes == 2 && character < 0x800) || (extraBytes == 3 && character < 0x10000);
    const bool isSurrogate = character >= 0xD800 && character <= 0xDFFF;
    if (isOverlong || isSurrogate || character > 0x10FFFF)
        return REPLACEMENT_CHARACTER;

    position += extraBytes;
    return character;
}

size_t previousPosition(const std::string& utf8, size_t position)
{
    constexpr size_t MAX_CHARACTER_BYTES = 4;
    size_t start = position - 1;
    while (start > 0 && position - start < MAX_CHARACTER_BYTES && isContinuationByte(utf8[start]))
        --start;

    size_t end = start;
    nextCharacter(utf8, end);
    return end == position ? start : position - 1; // in a broken sequence, every byte counts as a character
}

void appendCharacter(std::string& utf8, char32_t character)
{
    if (character < 0x80) {
        utf8 += char(character);
    } else if (character < 0x800) {
        utf8 += char(0xC0 | character >> 6);
        utf8 += char(0x80 | (character & 0x3F));
    } else if (character < 0x10000) {
        utf8 += char(0xE0 | character >> 12);
        utf8 += char(0x80 | (character >> 6 & 0x3F));
        utf8 += char(0x80 | (character & 0x3F));
    } else {
        utf8 += char(0xF0 | character >> 18);
        utf8 += char(0x80 | (character >> 12 & 0x3F));
        utf8 += char(0x80 | (character >> 6 & 0x3F));
        utf8 += char(0x80 | (character & 0x3F));
    }
}

size_t utf16Length(char32_t character)
{
    return character < FIRST_PAIRED_CHARACTER ? 1 : 2;
}

size_t utf16Length(const std::string& utf8)
{
    size_t length = 0;
    for (size_t position = 0; position < utf8.size();)
        length += utf16Length(nextCharacter(utf8, position));

    return length;
}

std::string fromWindows1252(const char* bytes, size_t length)
{
    std::string utf8;
    utf8.reserve(length);
    for (size_t i = 0; i < length; ++i)
        appendCharacter(utf8, decodeWindows1252(uint8_t(bytes[i])));

    return utf8;
}

std::string toWindows1252(const std::string& utf8)
{
    std::string bytes;
    bytes.reserve(utf8.size());
    for (size_t position = 0; position < utf8.size();) {
        const int byte = encodeWindows1252(nextCharacter(utf8, position));
        bytes += byte < 0 ? '_' : char(byte);
    }

    return bytes;
}

bool existsInWindows1252(char32_t character)
{
    return encodeWindows1252(character) >= 0;
}

std::string fromUtf16(const uint16_t* units, size_t length)
{
    std::string utf8;
    utf8.reserve(length);
    for (size_t i = 0; i < length; ++i) {
        const uint16_t unit = units[i];
        if (!isHighSurrogate(unit) && !isLowSurrogate(unit)) {
            appendCharacter(utf8, unit);
        } else if (isHighSurrogate(unit) && i + 1 < length && isLowSurrogate(units[i + 1])) {
            ++i;
            appendCharacter(utf8, FIRST_PAIRED_CHARACTER + ((unit & 0x3FFu) << 10 | (units[i] & 0x3FFu)));
        } else {
            appendCharacter(utf8, REPLACEMENT_CHARACTER);
        }
    }

    return utf8;
}

std::vector<uint16_t> toUtf16(const std::string& utf8)
{
    std::vector<uint16_t> units;
    units.reserve(utf8.size());
    for (size_t position = 0; position < utf8.size();) {
        const char32_t character = nextCharacter(utf8, position);
        if (character < FIRST_PAIRED_CHARACTER) {
            units.push_back(uint16_t(character));
        } else {
            const char32_t offset = character - FIRST_PAIRED_CHARACTER;
            units.push_back(uint16_t(0xD800 | offset >> 10));
            units.push_back(uint16_t(0xDC00 | (offset & 0x3FF)));
        }
    }

    return units;
}

char32_t toUpper(char32_t character)
{
    return ff_wtoupper(character);
}

bool equalsIgnoringCase(std::string_view left, std::string_view right)
{
    const auto isSame = [](char a, char b) { return toLowerAscii(a) == toLowerAscii(b); };
    return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(), isSame);
}

std::string foldCase(const std::string& utf8)
{
    std::string folded;
    folded.reserve(utf8.size());
    for (size_t position = 0; position < utf8.size();)
        appendCharacter(folded, toUpper(nextCharacter(utf8, position)));

    return folded;
}

int compareNaturally(const std::string& left, const std::string& right)
{
    size_t leftPosition = 0;
    size_t rightPosition = 0;
    while (leftPosition < left.size() && rightPosition < right.size()) {
        if (isDigit(left[leftPosition]) && isDigit(right[rightPosition])) {
            if (const int order = compareNumbers(left, leftPosition, right, rightPosition))
                return order;

            continue;
        }

        const uint8_t a = uint8_t(toLowerAscii(left[leftPosition++]));
        const uint8_t b = uint8_t(toLowerAscii(right[rightPosition++]));
        if (a != b)
            return a < b ? -1 : 1;
    }

    const size_t leftRemaining = left.size() - leftPosition;
    const size_t rightRemaining = right.size() - rightPosition;
    if (leftRemaining != rightRemaining)
        return leftRemaining < rightRemaining ? -1 : 1;

    return left.compare(right); // "disc 02" and "Disc 2" still need a stable order
}

bool endsWithIgnoringCase(std::string_view value, std::string_view suffix)
{
    return value.size() >= suffix.size() && equalsIgnoringCase(value.substr(value.size() - suffix.size()), suffix);
}

} // namespace text
