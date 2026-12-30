// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/text_document.h"

#include "core/text.h"

#include <algorithm>
#include <utility>

namespace {

constexpr std::string_view BYTE_ORDER_MARK = "\xEF\xBB\xBF"; // some Windows programs begin UTF-8 with it

bool isAscii(const std::string& bytes)
{
    return std::all_of(bytes.begin(), bytes.end(), [](char byte) { return uint8_t(byte) < 0x80; });
}

bool isUtf8(const std::string& bytes)
{
    for (size_t position = 0; position < bytes.size();) {
        const size_t start = position;
        const char32_t character = text::nextCharacter(bytes, position);
        if (character == text::REPLACEMENT_CHARACTER && position == start + 1)
            return false; // a broken sequence. The real character has three bytes.
    }

    return true;
}

} // namespace

std::string_view TextDocument::bytesOf(Ending ending)
{
    switch (ending) {
    case Ending::None:                   return "";
    case Ending::LineFeed:               return "\n";
    case Ending::CarriageReturnLineFeed: return "\r\n";
    }

    return "";
}

Status TextDocument::load(const std::string& contents, Encoding encodingOfAscii)
{
    const auto startsWith = [&contents](std::string_view mark) { return contents.compare(0, mark.size(), mark) == 0; };
    const bool isUtf16 = startsWith("\xFF\xFE") || startsWith("\xFE\xFF");
    if (isUtf16 || contents.find('\0') != std::string::npos)
        return Status::Unsupported;

    const size_t lineFeeds = size_t(std::count(contents.begin(), contents.end(), '\n'));
    const bool isLastLineOpen = !contents.empty() && contents.back() != '\n';
    if (contents.size() > MAX_BYTES || lineFeeds + isLastLineOpen > MAX_LINES)
        return Status::FileTooLarge;

    byteCount_ = contents.size();
    encoding_ = isAscii(contents) ? encodingOfAscii : isUtf8(contents) ? Encoding::Utf8 : Encoding::Windows1252;

    std::string_view rest = contents;
    hasByteOrderMark_ = startsWith(BYTE_ORDER_MARK);
    if (hasByteOrderMark_)
        rest.remove_prefix(BYTE_ORDER_MARK.size());

    lines_.clear();
    lines_.reserve(lineFeeds + 1);
    while (!rest.empty()) {
        std::string_view line = rest.substr(0, rest.find('\n'));
        Ending ending = Ending::None;
        if (line.size() < rest.size()) {
            rest.remove_prefix(line.size() + 1);
            ending = Ending::LineFeed;
            if (!line.empty() && line.back() == '\r') {
                line.remove_suffix(1);
                ending = Ending::CarriageReturnLineFeed;
            }
        } else {
            rest = {};
        }

        lines_.push_back({std::string(line), ending});
    }

    if (lines_.empty())
        lines_.emplace_back();

    usualEnding_ = lines_[0].ending == Ending::None ? Ending::CarriageReturnLineFeed : lines_[0].ending;
    return Status::Ok;
}

std::string TextDocument::contents() const
{
    std::string contents;
    contents.reserve(byteCount_);
    if (hasByteOrderMark_)
        contents += BYTE_ORDER_MARK;

    for (const Line& line : lines_) {
        contents += line.bytes;
        contents += bytesOf(line.ending);
    }

    return contents;
}

std::string TextDocument::line(int index) const
{
    const std::string& bytes = lines_[index].bytes;
    return encoding_ == Encoding::Utf8 ? bytes : text::fromWindows1252(bytes.data(), bytes.size());
}

std::string TextDocument::encode(const std::string& utf8) const
{
    return encoding_ == Encoding::Utf8 ? utf8 : text::toWindows1252(utf8);
}

bool TextDocument::canHave(char32_t character) const
{
    const bool isControl = (character < 0x20 && character != U'\t') || character == 0x7F;
    return !isControl && (encoding_ == Encoding::Utf8 || text::existsInWindows1252(character));
}

// ---- Changes ----------------------------------------------------------------

bool TextDocument::setLine(int index, const std::string& utf8)
{
    std::string& bytes = lines_[index].bytes;
    std::string newBytes = encode(utf8);
    if (newBytes.size() > bytes.size() && !hasRoomFor(newBytes.size() - bytes.size()))
        return false;

    byteCount_ += newBytes.size() - bytes.size();
    bytes = std::move(newBytes);
    completeEndings();
    return true;
}

bool TextDocument::insertLine(int index, const std::string& utf8)
{
    Line line = {encode(utf8), usualEnding_};
    if (!hasRoomFor(line.bytes.size()) || lines_.size() >= MAX_LINES)
        return false;

    byteCount_ += line.bytes.size() + bytesOf(line.ending).size();
    lines_.insert(lines_.begin() + index, std::move(line));
    completeEndings();
    return true;
}

// The endings stay in their places, because the last line may have none.
void TextDocument::swapLines(int index, int otherIndex)
{
    std::swap(lines_[index].bytes, lines_[otherIndex].bytes);
    completeEndings();
}

void TextDocument::removeLine(int index)
{
    byteCount_ -= lines_[index].bytes.size() + bytesOf(lines_[index].ending).size();
    lines_.erase(lines_.begin() + index);
    if (lines_.empty())
        lines_.emplace_back();
}

bool TextDocument::hasRoomFor(size_t bytes) const
{
    constexpr size_t ENDINGS = 4; // of a new line, and of the last one if it had none
    return byteCount_ + bytes + ENDINGS <= MAX_BYTES;
}

// Only the last line may be without an ending, as it can be in a file. If it is empty, it gets one, too,
// or it would be missing when the file is opened again.
void TextDocument::completeEndings()
{
    const auto complete = [this](Line& line) {
        if (line.ending == Ending::None) {
            line.ending = usualEnding_;
            byteCount_ += bytesOf(line.ending).size();
        }
    };

    if (lines_.size() < 2)
        return;

    complete(lines_[lines_.size() - 2]);
    if (lines_.back().bytes.empty())
        complete(lines_.back());
}
