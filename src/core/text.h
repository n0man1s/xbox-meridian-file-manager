// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// All text inside the app is UTF-8. FATX stores one byte per character in
// Windows-1252, and NTFS stores UTF-16.
namespace text {

constexpr char32_t REPLACEMENT_CHARACTER = 0xFFFD;

// Decodes the character at `position` and moves `position` past it. Broken
// sequences yield REPLACEMENT_CHARACTER and advance one byte.
char32_t nextCharacter(const std::string& utf8, size_t& position);

// Where the character in front of `position` starts. There has to be one.
size_t previousPosition(const std::string& utf8, size_t position);

void appendCharacter(std::string& utf8, char32_t character);

// In units of UTF-16, which is how FAT and NTFS count. Characters from 0x10000 on have two of them.
size_t utf16Length(char32_t character);
size_t utf16Length(const std::string& utf8);

std::string fromWindows1252(const char* bytes, size_t length);

// Characters without a Windows-1252 equivalent become '_'.
std::string toWindows1252(const std::string& utf8);

bool existsInWindows1252(char32_t character);

// Halves of a pair without the other half become REPLACEMENT_CHARACTER.
std::string fromUtf16(const uint16_t* units, size_t length);
std::vector<uint16_t> toUtf16(const std::string& utf8);

char32_t toUpper(char32_t character); // of any alphabet, as far as FAT and NTFS know it

// ASCII-only case folding, which is how FATX compares names.
bool equalsIgnoringCase(std::string_view left, std::string_view right);

// Makes texts equal that differ only in upper and lower case, as FAT and NTFS compare names.
// Covers all letters, not only those of ASCII.
std::string foldCase(const std::string& utf8);

// Ordering for file lists: ignores case and sorts digit runs by value ("Disc 2" before "Disc 10").
int compareNaturally(const std::string& left, const std::string& right);

bool endsWithIgnoringCase(std::string_view value, std::string_view suffix);

} // namespace text
