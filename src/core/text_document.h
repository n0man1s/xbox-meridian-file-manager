// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/status.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

enum class Encoding : uint8_t { Windows1252, Utf8 };

// The lines of a text file. They stay as they are in the file, so that everything that
// nobody has edited is written back without the slightest change. There is always at least one line.
class TextDocument {
public:
    // These limits make sure that any text fits into the memory of the Xbox.
    static constexpr uint32_t MAX_BYTES = 1024 * 1024;
    static constexpr uint32_t MAX_LINES = 65536;

    // Takes over what is in a file. Fails with Unsupported if that is not text. A text that consists
    // of ASCII only could have either encoding, so the caller has to know which one is common there.
    Status load(const std::string& contents, Encoding encodingOfAscii);

    // What has to be in the file.
    std::string contents() const;

    int lineCount() const { return int(lines_.size()); }
    std::string line(int index) const; // in UTF-8, without its ending

    // Whether a line can have this character. Depends on the encoding of the file.
    bool canHave(char32_t character) const;

    // These two change nothing and return false if the text would become too large.
    bool setLine(int index, const std::string& utf8);
    bool insertLine(int index, const std::string& utf8); // in front of the one with this index, or behind the last one

    void swapLines(int index, int otherIndex);
    void removeLine(int index);

private:
    enum class Ending : uint8_t { None, LineFeed, CarriageReturnLineFeed };

    struct Line {
        std::string bytes;
        Ending ending = Ending::None; // only the last line can have none
    };

    static std::string_view bytesOf(Ending ending);
    std::string encode(const std::string& utf8) const;
    bool hasRoomFor(size_t bytes) const;
    void completeEndings();

    std::vector<Line> lines_ = std::vector<Line>(1);
    Encoding encoding_ = Encoding::Windows1252;
    bool hasByteOrderMark_ = false;
    Ending usualEnding_ = Ending::CarriageReturnLineFeed;
    size_t byteCount_ = 0; // of the whole file
};
