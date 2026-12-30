// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs.h"

#include "ui/text_layout.h"
#include "ui/theme.h"

#include <algorithm>
#include <atomic>
#include <optional>

namespace {

constexpr int DIALOG_WIDTH = 400;

void drawLines(Canvas& canvas, const Rect& area, const std::vector<std::string>& lines)
{
    int y = area.y;
    for (const std::string& line : lines) {
        canvas.drawText(BODY_FONT, {area.x, y, area.width, BODY_FONT.lineHeight}, theme::TEXT, line);
        y += BODY_FONT.lineHeight;
    }
}

// Shows the dialog that has just been drawn, and returns the button out of `answers` that the user presses.
Button waitForAnswer(Screen& screen, const std::vector<Hint>& answers)
{
    screen.show();

    for (;;) {
        const ButtonSet pressed = screen.nextFrame();
        for (const Hint& answer : answers) {
            if (pressed.has(answer.button))
                return answer.button;
        }
    }
}

Button showText(Screen& screen, const std::string& title, const std::string& message, const std::vector<Hint>& answers)
{
    const std::vector<std::string> lines = wrapText(BODY_FONT, message, DIALOG_WIDTH);
    const DialogBox box(screen, title, DIALOG_WIDTH, int(lines.size()) * BODY_FONT.lineHeight, answers);
    drawLines(screen.canvas(), box.content(), lines);
    return waitForAnswer(screen, answers);
}

} // namespace

void showMessage(Screen& screen, const std::string& title, const std::string& message)
{
    showText(screen, title, message, {{Button::A, "OK"}});
}

bool confirm(Screen& screen, const std::string& title, const std::string& message, const char* action)
{
    return showText(screen, title, message, {{Button::A, action}, {Button::B, "Cancel"}}) == Button::A;
}

bool confirmCritical(Screen& screen, const std::string& warning, const std::string& question, const char* action)
{
    return choose(screen, CRITICAL_TITLE, warning + "\n" + question, {"Cancel", std::string(action) + " anyway"}) == 1;
}

bool confirmLaunch(Screen& screen, const std::string& fileName, const ProgramInfo& program)
{
    constexpr int GAP = 14; // between the picture and the text
    const bool hasImage = !program.image.isEmpty();
    const bool hasTitle = !program.title.empty() && BODY_FONT.canShow(program.title); // the font has no Japanese

    const int textLeft = hasImage ? TitleImage::SIZE + GAP : 0;
    const int textWidth = DIALOG_WIDTH - textLeft;

    const std::string question = "Launch " + (hasTitle ? program.title : fileName) + "?";
    const std::vector<std::string> lines = wrapText(BODY_FONT, question, textWidth);
    const int questionHeight = int(lines.size()) * BODY_FONT.lineHeight;
    const int textHeight = questionHeight + (hasTitle ? BODY_FONT.lineHeight : 0);

    const std::vector<Hint> answers = {{Button::A, "Yes"}, {Button::B, "No"}};
    const DialogBox box(screen, "Launch program", DIALOG_WIDTH,
                        hasImage ? std::max(textHeight, TitleImage::SIZE) : textHeight, answers);

    const Rect& content = box.content();
    Canvas& canvas = screen.canvas();
    if (hasImage)
        canvas.drawImage(content.x, content.y, program.image.pixels.data(), TitleImage::SIZE, TitleImage::SIZE);

    const Rect text = {content.x + textLeft, content.y + (content.height - textHeight) / 2, textWidth, textHeight};
    drawLines(canvas, text, lines);

    if (hasTitle)
        canvas.drawText(BODY_FONT, {text.x, text.y + questionHeight, textWidth, BODY_FONT.lineHeight},
                        theme::FAINT_TEXT, fitName(BODY_FONT, fileName, textWidth));

    return waitForAnswer(screen, answers) == Button::A;
}

int choose(Screen& screen, const std::string& title, const std::string& message,
           const std::vector<std::string>& options)
{
    int width = message.empty() ? MENU_WIDTH : DIALOG_WIDTH;
    for (const std::string& option : options)
        width = std::max(width, BODY_FONT.widthOf(option) + 2 * theme::PADDING);

    std::vector<std::string> lines;
    if (!message.empty())
        lines = wrapText(BODY_FONT, message + "\n", width);

    const int messageHeight = int(lines.size()) * BODY_FONT.lineHeight;
    const int optionCount = int(options.size());

    DialogBox box(screen, title, width, messageHeight + optionCount * theme::ROW_HEIGHT,
                  {{Button::A, "Select"}, {Button::B, "Cancel"}});
    Canvas& canvas = screen.canvas();
    int cursor = 0;
    for (;;) {
        box.clear();
        drawLines(canvas, box.content(), lines);

        for (int i = 0; i < optionCount; ++i) {
            const Rect row = {box.content().x, box.content().y + messageHeight + i * theme::ROW_HEIGHT, width,
                              theme::ROW_HEIGHT};
            if (i == cursor)
                canvas.fill(row, theme::CURSOR);

            canvas.drawText(BODY_FONT, row.inset(theme::PADDING, 0), i == cursor ? theme::CURSOR_TEXT : theme::TEXT,
                            options[i]);
        }

        screen.show();

        const ButtonSet pressed = screen.nextPress();
        if (pressed.has(Button::A))
            return cursor;
        if (pressed.has(Button::B) || pressed.has(Button::Back))
            return NO_CHOICE;

        if (pressed.has(Button::Up))
            cursor = (cursor + optionCount - 1) % optionCount;

        if (pressed.has(Button::Down))
            cursor = (cursor + 1) % optionCount;
    }
}

void showMenu(Screen& screen, const std::string& title, const std::vector<MenuItem>& items)
{
    std::vector<std::string> captions;
    for (const MenuItem& item : items)
        captions.push_back(item.caption);

    const int choice = choose(screen, title, "", captions);
    if (choice != NO_CHOICE)
        items[choice].run();
}

void runAndWait(Screen& screen, const std::function<void()>& job)
{
    constexpr uint32_t PATIENCE_MS = 400;

    std::atomic<bool> isDone{false};
    screen.platform().runOnWorker([&job, &isDone] {
        job();
        isDone = true;
    });

    const uint32_t start = screen.platform().milliseconds();
    std::optional<DialogBox> box;
    while (!isDone) {
        screen.nextFrame();

        if (!box && screen.platform().milliseconds() - start > PATIENCE_MS) {
            box.emplace(screen, "Please wait", MENU_WIDTH, BODY_FONT.lineHeight, std::vector<Hint>{});
            drawLines(screen.canvas(), box->content(), {"Drive is busy"});
            screen.show();
        }
    }
}
