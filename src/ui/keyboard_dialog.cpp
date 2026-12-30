// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/keyboard_dialog.h"

#include "core/text.h"
#include "ui/dialogs.h"
#include "ui/theme.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <utility>

namespace {

constexpr int COLUMNS = 11;
constexpr int CHARACTER_ROWS = 4;
constexpr int COMMAND_ROW = CHARACTER_ROWS; // follows the characters

constexpr int KEY_WIDTH = 38;
constexpr int KEY_HEIGHT = 28;
constexpr int KEY_GAP = 2;
constexpr int TEXT_HEIGHT = 30;
constexpr int GAP = 12;
constexpr int WIDTH = COLUMNS * KEY_WIDTH;
constexpr int HEIGHT = TEXT_HEIGHT + GAP + (CHARACTER_ROWS + 1) * KEY_HEIGHT;

// The first two pages have all characters of ASCII. What often goes together in settings files and XML is close
// together.
enum Page { LETTERS, SYMBOLS, ACCENTS };

constexpr char32_t PAGES[][CHARACTER_ROWS][COLUMNS + 1] = {
    {U"1234567890-", U"qwertyuiop_", U"asdfghjkl.,", U"zxcvbnm()[]"},
    {U"!?@$%*+~^`°", U":<>=\"';#&{}", U"\\/|§©®™£€¥¢", U"±×÷¹²³¼½¾¶\t"},
    {U"àáâäãåæçèéê", U"ëìíîïñòóôöõ", U"øœùúûüýÿßðþ", U"šžµªº¿¡«»´·"},
};

enum class Command : uint8_t { Shift, Symbols, Space, Accents, Erase, Done };

struct CommandKey {
    Command command;
    const char* caption;
    int firstColumn;
    int columnCount;
};

constexpr CommandKey COMMAND_KEYS[] = {
    {Command::Shift, "Shift", 0, 2}, {Command::Symbols, "#=/", 2, 1}, {Command::Accents, "é", 3, 1},
    {Command::Space, "Space", 4, 3}, {Command::Erase, "Erase", 7, 2}, {Command::Done, "Done", 9, 2},
};

const CommandKey& commandKeyAt(int column)
{
    return *std::find_if(std::begin(COMMAND_KEYS), std::end(COMMAND_KEYS),
                         [column](const CommandKey& key) { return column < key.firstColumn + key.columnCount; });
}

// A tab has no picture of its own.
char32_t shownCharacter(char32_t character)
{
    return character == U'\t' ? U'→' : character;
}

int advanceOf(char32_t character)
{
    return BODY_FONT.glyphFor(shownCharacter(character)).advance;
}

std::string toUtf8(char32_t character)
{
    std::string result;
    text::appendCharacter(result, character);
    return result;
}

// What may be written with the keyboard.
struct Rules {
    std::function<bool(char32_t)> isAllowed;
    std::function<bool(const std::string&)> isComplete; // whether the user can be done with this text
    size_t maxLength = std::numeric_limits<size_t>::max(); // as counted by text::utf16Length()
    bool hasCapitalsOnly = false;
    bool isLongWork = false; // The user is asked before it is thrown away.
};

class Keyboard {
public:
    Keyboard(Screen& screen, const std::string& title, Rules rules, const std::string& text, size_t caret)
        : screen_(screen),
          title_(title),
          rules_(std::move(rules)),
          oldText_(text),
          text_(text),
          caret_(caret),
          box_(screen, title, WIDTH, HEIGHT,
               {{Button::A, "Type"},
                {Button::X, "Erase"},
                {Button::LeftTrigger, ""},
                {Button::RightTrigger, "Move caret"},
                {Button::Start, "Done"},
                {Button::B, "Cancel"}})
    {}

    // Returns false when the user cancels.
    bool run()
    {
        for (;;) {
            draw();
            const ButtonSet pressed = screen_.nextPress(repetition());

            if (pressed.has(Button::B) && mayGiveUp())
                return false;

            const bool isDone = pressed.has(Button::Start) || (pressed.has(Button::A) && isOnCommand(Command::Done));
            if (isDone && rules_.isComplete(text_))
                return true;

            if (pressed.has(Button::A))
                pressKey();

            if (pressed.has(Button::X))
                erase();

            if (pressed.has(Button::Y))
                insert(U' ');

            if (pressed.has(Button::White) || pressed.has(Button::LeftStick))
                isShifted_ = !isShifted_;

            if (pressed.has(Button::Black))
                toggle(SYMBOLS);

            if (pressed.has(Button::Back))
                caret_ = caret_ > 0 ? 0 : text_.size();

            moveCursor(pressed); // last, because A belongs to the key that the cursor was on until now
        }
    }

    const std::string& text() const { return text_; }

private:
    bool isOnCommand(Command command) const { return row_ == COMMAND_ROW && commandKeyAt(column_).command == command; }

    bool mayGiveUp()
    {
        return !rules_.isLongWork || text_ == oldText_ || confirm(screen_, title_, "Discard changes?", "Discard");
    }

    // Moving, typing and erasing repeat. Shift and other pages do not, as they would only flicker, nor does Done.
    Repetition repetition() const
    {
        Repetition result;
        result.delayMs = 300;
        result.buttons.addAll({Button::X, Button::Y});
        if (row_ != COMMAND_ROW || isOnCommand(Command::Space) || isOnCommand(Command::Erase))
            result.buttons.add(Button::A);

        return result;
    }

    char32_t characterAt(int row, int column) const
    {
        const char32_t character = PAGES[page_][row][column];
        return isShifted_ || rules_.hasCapitalsOnly ? text::toUpper(character) : character;
    }

    // Shows this page, or the letters if it is there already.
    void toggle(Page page) { page_ = page_ == page ? LETTERS : page; }

    void moveCursor(ButtonSet pressed)
    {
        constexpr int ROWS = CHARACTER_ROWS + 1;
        if (pressed.has(Button::Up))
            row_ = (row_ + ROWS - 1) % ROWS;

        if (pressed.has(Button::Down))
            row_ = (row_ + 1) % ROWS;

        if (pressed.has(Button::Left)) {
            const int firstColumn = row_ == COMMAND_ROW ? commandKeyAt(column_).firstColumn : column_;
            column_ = (firstColumn + COLUMNS - 1) % COLUMNS;
        }

        if (pressed.has(Button::Right)) {
            const CommandKey& key = commandKeyAt(column_);
            column_ = (row_ == COMMAND_ROW ? key.firstColumn + key.columnCount : column_ + 1) % COLUMNS;
        }

        if (pressed.has(Button::LeftTrigger) && caret_ > 0)
            caret_ = text::previousPosition(text_, caret_);

        if (pressed.has(Button::RightTrigger) && caret_ < text_.size())
            text::nextCharacter(text_, caret_);
    }

    void pressKey()
    {
        if (row_ != COMMAND_ROW) {
            insert(characterAt(row_, column_));
            return;
        }

        switch (commandKeyAt(column_).command) {
        case Command::Shift:   isShifted_ = !isShifted_; break;
        case Command::Symbols: toggle(SYMBOLS); break;
        case Command::Space:   insert(U' '); break;
        case Command::Accents: toggle(ACCENTS); break;
        case Command::Erase:   erase(); break;
        case Command::Done:    break; // handled by run()
        }
    }

    void insert(char32_t character)
    {
        if (!rules_.isAllowed(character) || text::utf16Length(text_) >= rules_.maxLength)
            return;

        const std::string inserted = toUtf8(character);
        text_.insert(caret_, inserted);
        caret_ += inserted.size();
    }

    void erase()
    {
        if (caret_ == 0)
            return;

        const size_t start = text::previousPosition(text_, caret_);
        text_.erase(start, caret_ - start);
        caret_ = start;
    }

    void draw()
    {
        box_.clear();
        drawText();

        for (int row = 0; row < CHARACTER_ROWS; ++row) {
            for (int column = 0; column < COLUMNS; ++column) {
                const char32_t character = characterAt(row, column);
                const bool isFocused = row == row_ && column == column_;
                const std::string caption = character == U'\t' ? "Tab" : toUtf8(character);
                drawKey(row, column, 1, caption, isFocused, rules_.isAllowed(character));
            }
        }

        for (const CommandKey& key : COMMAND_KEYS) {
            const bool isEnabled = key.command != Command::Done || rules_.isComplete(text_);
            drawKey(COMMAND_ROW, key.firstColumn, key.columnCount, key.caption, isOnCommand(key.command), isEnabled);
        }

        screen_.show();
    }

    void drawKey(int row, int column, int columnCount, const std::string& caption, bool isFocused, bool isEnabled)
    {
        const Rect key = {box_.content().x + column * KEY_WIDTH,
                          box_.content().y + TEXT_HEIGHT + GAP + row * KEY_HEIGHT, columnCount * KEY_WIDTH - KEY_GAP,
                          KEY_HEIGHT - KEY_GAP};

        screen_.canvas().fill(key, isFocused ? theme::CURSOR : theme::PANEL);
        const Color textColor = !isEnabled ? theme::DISABLED_TEXT : isFocused ? theme::CURSOR_TEXT : theme::TEXT;
        screen_.canvas().drawText(BODY_FONT, key, textColor, caption, Align::Center);
    }

    // Shows the part of the text around the caret when the whole text does not fit.
    void drawText()
    {
        Canvas& canvas = screen_.canvas();
        const Rect field = {box_.content().x, box_.content().y, WIDTH - KEY_GAP, TEXT_HEIGHT};
        canvas.fill(field, theme::TRACK);
        canvas.drawFrame(field, theme::BORDER);

        const Rect line = field.inset(theme::PADDING, 0);
        const int widthBehindCaret = widthOf(caret_, endOfPart(caret_, line.width / 4));
        const size_t start = startOfPart(caret_, line.width - widthBehindCaret);

        std::string shown;
        for (size_t position = start, end = endOfPart(start, line.width); position < end;)
            text::appendCharacter(shown, shownCharacter(text::nextCharacter(text_, position)));

        canvas.drawText(BODY_FONT, line, theme::TEXT, shown);
        canvas.fill({line.x + widthOf(start, caret_), field.y + 6, 2, field.height - 12}, theme::ACCENT);
    }

    int widthOf(size_t start, size_t end) const
    {
        int width = 0;
        while (start < end)
            width += advanceOf(text::nextCharacter(text_, start));

        return width;
    }

    // The longest part of the text that begins at `start` and fits into `width`, and the longest one that ends at
    // `end`.
    size_t endOfPart(size_t start, int width) const
    {
        for (size_t next = start; next < text_.size(); start = next) {
            width -= advanceOf(text::nextCharacter(text_, next));
            if (width < 0)
                break;
        }

        return start;
    }

    size_t startOfPart(size_t end, int width) const
    {
        while (end > 0) {
            const size_t previous = text::previousPosition(text_, end);
            size_t position = previous;
            width -= advanceOf(text::nextCharacter(text_, position));
            if (width < 0)
                break;

            end = previous;
        }

        return end;
    }

    Screen& screen_;
    const std::string title_;
    const Rules rules_;
    const std::string oldText_;
    std::string text_;
    size_t caret_; // byte position in text_
    DialogBox box_;

    int row_ = 1;
    int column_ = 0;
    bool isShifted_ = false;
    Page page_ = LETTERS;
};

// Returns false when the user gives up. `text` is unchanged then.
bool edit(Screen& screen, const std::string& title, Rules rules, size_t caret, std::string& text)
{
    Keyboard keyboard(screen, title, std::move(rules), text, caret);
    if (!keyboard.run())
        return false;

    text = keyboard.text();
    return true;
}

} // namespace

bool editName(Screen& screen, const std::string& title, const NameRules& nameRules, std::string& name)
{
    Rules rules;
    rules.isAllowed = [&nameRules](char32_t character) { return isLegalCharacter(character, nameRules); };
    rules.isComplete = [&nameRules](const std::string& text) { return isLegalName(text, nameRules); };
    rules.maxLength = nameRules.maxLength;
    rules.hasCapitalsOnly = nameRules.characterSet == CharacterSet::UpperCaseAscii;

    return edit(screen, title, std::move(rules), nameRules.hasExtensions ? extensionStart(name) : name.size(), name);
}

bool editLine(Screen& screen, const std::string& title, std::function<bool(char32_t)> isAllowed, std::string& line)
{
    Rules rules;
    rules.isAllowed = std::move(isAllowed);
    rules.isComplete = [](const std::string&) { return true; };
    rules.isLongWork = true;

    return edit(screen, title, std::move(rules), line.size(), line);
}
