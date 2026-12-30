// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/name_rules.h"

#include "core/text.h"

#include <cstring>

const NameRules WINDOWS_NAME_RULES = {"\"*/:<>?\\|", 255, CharacterSet::Unicode, true, true};

// Same table as the Xbox kernel uses when it validates FATX names.
const NameRules FATX_NAME_RULES = {"\"*+,/:;<=>?\\|", 42, CharacterSet::Windows1252, false, true};

// FAT stores the name of a drive in the character set of the computer's language, so only ASCII is the same everywhere.
const NameRules FAT_LABEL_RULES = {"\"*+,./:;<=>?[\\]|", 11, CharacterSet::UpperCaseAscii, true, false};
const NameRules EXFAT_LABEL_RULES = {"\"*/:<>?\\|", 11, CharacterSet::Unicode, true, false};

namespace {

constexpr char SUBSTITUTE = '_';
constexpr size_t LONGEST_KEPT_EXTENSION = 10; // longer "extensions" are just names with dots in them

std::string shorten(const std::string& name, size_t maxLength)
{
    std::string result;
    size_t length = 0;
    for (size_t position = 0; position < name.size();) {
        const char32_t character = text::nextCharacter(name, position);
        length += text::utf16Length(character);
        if (length > maxLength)
            break;

        text::appendCharacter(result, character);
    }

    return result;
}

bool endsWithDotOrSpace(const std::string& name)
{
    return !name.empty() && (name.back() == '.' || name.back() == ' ');
}

void trimTrailingDotsAndSpaces(std::string& name)
{
    while (endsWithDotOrSpace(name))
        name.pop_back();
}

std::string replaceIllegalCharacters(const std::string& name, const NameRules& rules)
{
    std::string result;
    for (size_t position = 0; position < name.size();) {
        const char32_t character = text::nextCharacter(name, position);
        text::appendCharacter(result, isLegalCharacter(character, rules) ? character : char32_t(SUBSTITUTE));
    }

    return result;
}

std::string buildLegalName(const std::string& name, const std::string& marker, const NameRules& rules)
{
    const bool isUpperCase = rules.characterSet == CharacterSet::UpperCaseAscii;
    std::string clean = replaceIllegalCharacters(isUpperCase ? text::foldCase(name) : name, rules);
    if (rules.trimsTrailingDots)
        trimTrailingDotsAndSpaces(clean);

    const size_t split = rules.hasExtensions ? extensionStart(clean) : clean.size();
    const std::string ending = marker + clean.substr(split);
    std::string stem = shorten(clean.substr(0, split), rules.maxLength - text::utf16Length(ending));
    if (stem.empty() || clean == "." || clean == "..")
        stem = std::string(1, SUBSTITUTE);

    std::string result = stem + ending;
    if (rules.trimsTrailingDots)
        trimTrailingDotsAndSpaces(result);

    return result;
}

} // namespace

bool isLegalCharacter(char32_t character, const NameRules& rules)
{
    if (character < 0x20 || character == 0x7F || character == text::REPLACEMENT_CHARACTER)
        return false;
    if (character < 0x80 && std::strchr(rules.illegalCharacters, int(character)))
        return false;

    switch (rules.characterSet) {
    case CharacterSet::UpperCaseAscii: return character < 0x80 && !(character >= U'a' && character <= U'z');
    case CharacterSet::Windows1252:    return character < 0x80 || text::existsInWindows1252(character);
    case CharacterSet::Unicode:        return true;
    }

    return false;
}

size_t extensionStart(const std::string& name)
{
    const size_t dot = name.rfind('.');
    const bool hasExtension = dot != std::string::npos && dot > 0 && name.size() - dot <= LONGEST_KEPT_EXTENSION;
    return hasExtension ? dot : name.size();
}

bool isLegalName(const std::string& name, const NameRules& rules)
{
    if (name.empty() || name == "." || name == ".." || text::utf16Length(name) > rules.maxLength)
        return false;
    if (rules.trimsTrailingDots && endsWithDotOrSpace(name))
        return false;

    for (size_t position = 0; position < name.size();) {
        if (!isLegalCharacter(text::nextCharacter(name, position), rules))
            return false;
    }

    return true;
}

std::string makeLegalName(const std::string& name, const NameRules& rules)
{
    return isLegalName(name, rules) ? name : buildLegalName(name, "", rules);
}

std::string makeNumberedName(const std::string& name, unsigned number, const NameRules& rules)
{
    return buildLegalName(name, " (" + std::to_string(number) + ")", rules);
}
