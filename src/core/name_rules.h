// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>

enum class CharacterSet : uint8_t { UpperCaseAscii, Windows1252, Unicode };

// What a file system accepts as the name of one file or folder, or of a drive.
struct NameRules {
    const char* illegalCharacters; // on top of control characters, which are never allowed
    uint32_t maxLength;            // as counted by text::utf16Length()
    CharacterSet characterSet;
    bool trimsTrailingDots;        // true: names may not end in a dot or a space
    bool hasExtensions;            // true: what follows the last dot is worth keeping when a name is shortened
};

extern const NameRules WINDOWS_NAME_RULES; // FAT, exFAT and NTFS
extern const NameRules FATX_NAME_RULES;
extern const NameRules FAT_LABEL_RULES;
extern const NameRules EXFAT_LABEL_RULES;

bool isLegalCharacter(char32_t character, const NameRules& rules);
bool isLegalName(const std::string& name, const NameRules& rules);

// Closest legal name: letters become upper case if they have to, illegal characters become '_' and long
// names lose their middle, so that the extension survives. Returns legal names unchanged.
std::string makeLegalName(const std::string& name, const NameRules& rules);

// Same as makeLegalName, with "(2)", "(3)"... in front of the extension.
std::string makeNumberedName(const std::string& name, unsigned number, const NameRules& rules);

// Position of the dot in front of the extension, or the length of the name if it has none.
size_t extensionStart(const std::string& name);
