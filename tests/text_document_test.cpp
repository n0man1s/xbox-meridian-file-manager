// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests that a text file keeps every byte that nobody has edited, whatever its lines and encoding are like.

#include "check.h"
#include "core/text.h"
#include "core/text_document.h"

#include <random>
#include <string>
#include <vector>

namespace {

using Lines = std::vector<std::string>;

TextDocument open(const std::string& contents, Encoding encodingOfAscii = Encoding::Windows1252)
{
    TextDocument document;
    CHECK_OK(document.load(contents, encodingOfAscii));
    return document;
}

Lines linesOf(const TextDocument& document)
{
    Lines lines;
    for (int i = 0; i < document.lineCount(); ++i)
        lines.push_back(document.line(i));

    return lines;
}

void testLoading()
{
    CHECK(linesOf(open("")) == Lines({""}));
    CHECK(linesOf(open("a")) == Lines({"a"}));
    CHECK(linesOf(open("a\n")) == Lines({"a"}));
    CHECK(linesOf(open("a\r\n\r\nb")) == Lines({"a", "", "b"}));
    CHECK(linesOf(open("\n\n")) == Lines({"", ""}));
    CHECK(linesOf(open("a\rb\r\r\n")) == Lines({"a\rb\r"})); // only the pair ends a line

    TextDocument document;
    CHECK_STATUS(Status::Unsupported, document.load(std::string("a\0b", 3), Encoding::Utf8));
    CHECK_STATUS(Status::Unsupported, document.load("\xFF\xFE", Encoding::Utf8)); // UTF-16
    CHECK_STATUS(Status::Unsupported, document.load("\xFE\xFF\x4E\x2D", Encoding::Utf8));
}

void testEncodings()
{
    // The same word in both encodings, and with a byte order mark.
    CHECK(open("caf\xE9").line(0) == "caf\u00E9");
    CHECK(open("caf\xC3\xA9").line(0) == "caf\u00E9");
    CHECK(open("\xEF\xBB\xBF"
               "caf\xC3\xA9\n")
              .line(0)
          == "caf\u00E9");

    TextDocument mixed = open(
        "\xEF\xBB\xBF"
        "caf\xC3\xA9 caf\xE9"); // no UTF-8 in spite of the mark, which stays in front
    CHECK(mixed.line(0) == "caf\u00C3\u00A9 caf\u00E9" && mixed.insertLine(0, ""));
    CHECK(mixed.contents() == "\xEF\xBB\xBF\r\ncaf\xC3\xA9 caf\xE9");

    TextDocument windows = open("a\r\nb\xE9");
    CHECK(windows.setLine(0, "\u20AC"));
    CHECK(windows.contents() == "\x80\r\nb\xE9");
    CHECK(windows.canHave(U'\u20AC') && !windows.canHave(U'\u0416') && windows.canHave(U'\t')
          && !windows.canHave(U'\n'));

    TextDocument unicode = open(
        "\xEF\xBB\xBF"
        "a\nb");
    CHECK(unicode.setLine(0, "\u20AC"));
    CHECK(unicode.contents() == "\xEF\xBB\xBF" "\xE2\x82\xAC\nb");
    CHECK(unicode.canHave(U'\u0416'));

    CHECK(open("\xEF\xBF\xBD").line(0) == "\uFFFD"); // is no sign of a broken sequence by itself

    for (char32_t character = U' '; character <= U'~'; ++character)
        CHECK(windows.canHave(character) && unicode.canHave(character));

    TextDocument ascii = open("a", Encoding::Utf8);
    CHECK(ascii.setLine(0, "\u00E9"));
    CHECK(ascii.contents() == "\xC3\xA9");

    ascii = open("a", Encoding::Windows1252);
    CHECK(ascii.setLine(0, "\u00E9"));
    CHECK(ascii.contents() == "\xE9");
}

void testEndings()
{
    // New lines end like the first one.
    TextDocument document = open("a\nb\r\nc");
    CHECK(document.insertLine(1, "x"));
    CHECK(document.contents() == "a\nx\nb\r\nc");
    CHECK(document.insertLine(4, "y")); // behind the last line, which had no ending
    CHECK(document.contents() == "a\nx\nb\r\nc\ny\n");

    document.swapLines(2, 3);
    CHECK(document.contents() == "a\nx\nc\r\nb\ny\n");

    // An empty last line needs an ending, or else nobody could see it.
    document = open("a\r\nb");
    CHECK(document.setLine(1, ""));
    CHECK(document.contents() == "a\r\n\r\n");

    document = open("\r\nb");
    document.swapLines(0, 1);
    CHECK(document.contents() == "b\r\n\r\n");

    document = open("a\nb");
    document.removeLine(0);
    CHECK(document.contents() == "b");
    document.removeLine(0);
    CHECK(document.contents().empty() && document.lineCount() == 1);

    CHECK(document.insertLine(1, ""));
    CHECK(linesOf(document) == Lines({"", ""}) && document.contents() == "\n\n");
}

void testPreviousPosition()
{
    const std::string text = "a\u00E9\u20AC\U0001F600";
    size_t position = text.size();
    for (const size_t start : {6, 3, 1, 0}) {
        position = text::previousPosition(text, position);
        CHECK(position == start);
    }

    CHECK(text::previousPosition("a\xE2\x82", 3) == 2);
}

std::string randomContents(std::mt19937& random)
{
    constexpr const char* PIECES[] = {"\n",   "\r\n",     "\r",           "a",           "key = value", "\t", "\xE9",
                                      "\x81", "\xC3\xA9", "\xE2\x82\xAC", "\xEF\xBF\xBD"};
    std::string contents = random() % 4 == 0 ? "\xEF\xBB\xBF" : "";
    for (size_t i = random() % 12; i > 0; --i)
        contents += PIECES[random() % std::size(PIECES)];

    return contents;
}

// Whatever is done, the lines have to be the expected ones, and all of them are there when the file is opened again.
void testRandomChanges(std::mt19937& random)
{
    const std::string contents = randomContents(random);
    TextDocument document = open(contents);
    CHECK(document.contents() == contents);

    for (int i = 0; i < document.lineCount(); ++i)
        CHECK(document.setLine(i, document.line(i)));

    CHECK(document.contents() == contents || document.contents() == contents + "\n"
          || document.contents() == contents + "\r\n");

    Lines expected = linesOf(document);
    for (int change = 0; change < 8; ++change) {
        const int index = int(random() % expected.size());
        const int other = int(random() % expected.size());
        const std::string text = random() % 2 == 0 ? "" : "\u00FC";

        switch (random() % 4) {
        case 0:
            CHECK(document.setLine(index, text));
            expected[index] = text;
            break;
        case 1: {
            const int target = int(random() % (expected.size() + 1));
            CHECK(document.insertLine(target, text));
            expected.insert(expected.begin() + target, text);
            break;
        }
        case 2:
            document.swapLines(index, other);
            std::swap(expected[index], expected[other]);
            break;
        case 3:
            document.removeLine(index);
            expected.erase(expected.begin() + index);
            if (expected.empty())
                expected.emplace_back();

            break;
        }

        CHECK(linesOf(document) == expected);
        CHECK(open(document.contents()).lineCount() == document.lineCount());
    }
}

void testLimit()
{
    const std::string large(TextDocument::MAX_BYTES - 100, 'x');
    TextDocument document = open(large);
    CHECK(!document.insertLine(0, std::string(100, 'y')) && !document.setLine(0, large + std::string(100, 'y')));
    CHECK(document.contents() == large);

    int added = 0;
    while (document.insertLine(1, ""))
        ++added;

    CHECK(added > 40 && document.contents().size() <= TextDocument::MAX_BYTES);
    document.removeLine(0);
    CHECK(document.insertLine(0, std::string(100, 'y')));
    CHECK(document.contents().size() == size_t(100 + 2 + added * 2));

    // Even a text that is full can be opened, and its lines can become shorter.
    const std::string full(TextDocument::MAX_BYTES, 'x');
    document = open(full);
    CHECK(!document.setLine(0, full + "x") && document.setLine(0, "y") && document.contents() == "y");

    const std::string emptyLines(TextDocument::MAX_LINES, '\n');
    document = open(emptyLines.substr(1));
    CHECK(document.insertLine(0, "") && !document.insertLine(0, ""));
    CHECK(document.contents() == emptyLines);
    CHECK(open(emptyLines).lineCount() == int(TextDocument::MAX_LINES)); // It can be opened again.

    CHECK_STATUS(Status::FileTooLarge, document.load(emptyLines + "\n", Encoding::Utf8));
    CHECK_STATUS(Status::FileTooLarge, document.load(emptyLines + "x", Encoding::Utf8));
    CHECK_STATUS(Status::FileTooLarge, document.load(std::string(TextDocument::MAX_BYTES + 1, 'x'), Encoding::Utf8));
}

} // namespace

int main()
{
    testLoading();
    testEncodings();
    testEndings();
    testLimit();
    testPreviousPosition();

    std::mt19937 random(1);
    for (int i = 0; i < 20000; ++i)
        testRandomChanges(random);
}
