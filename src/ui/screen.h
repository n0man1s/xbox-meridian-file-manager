// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/button_reader.h"
#include "ui/drive_notice.h"
#include "ui/platform.h"

#include <string>
#include <vector>

// What a button does, for the line of hints at the bottom.
struct Hint {
    Button button;
    const char* action;
};

// The canvas together with the input that arrives while it is shown. Whatever
// is in front (the file manager, a dialog) runs its own loop of drawing,
// calling show() if something changed, and handling the presses from
// nextFrame() or nextPress().
class Screen {
public:
    explicit Screen(Platform& platform) : platform_(platform), notice_(platform) {}

    Platform& platform() { return platform_; }
    Canvas& canvas() { return canvas_; }
    DriveNotice& notice() { return notice_; }

    // Shows the canvas, or a part of it, with the notice in front.
    void show(const Rect& area = Canvas::AREA);

    // Waits for the next frame and returns the buttons that were pressed since the last one.
    // Buttons that are held count as pressed again and again, as `repetition` says.
    // Keeps the notice up to date meanwhile.
    ButtonSet nextFrame(const Repetition& repetition = {});

    // The same, but waits until there is such a button.
    ButtonSet nextPress(const Repetition& repetition = {});

private:
    Platform& platform_;
    Canvas canvas_;
    DriveNotice notice_;
    ButtonReader buttons_;
};

void drawHints(Canvas& canvas, const Rect& area, const std::vector<Hint>& hints);

// The background for the title of the panel or dialog that has the cursor, with a thin line below.
void fillActiveHeader(Canvas& canvas, const Rect& area);

// Which row of a list has to be the first one on the screen. The row with the cursor can be seen, none stays empty as
// long as there is something to show, and the list moves as little as possible.
int scrolledTo(int cursor, int firstVisible, int visibleCount, int count);

constexpr int SCROLL_BAR_WIDTH = 4;

// Shows on the right edge of `list` which part of it can be seen. Draws nothing if that is all of it.
void drawScrollBar(Canvas& canvas, const Rect& list, int firstVisible, int visibleCount, int count);

// A dialog in the middle of the dimmed screen. Puts the previous picture back when it is destroyed.
class DialogBox {
public:
    DialogBox(Screen& screen, const std::string& title, int contentWidth, int contentHeight,
              const std::vector<Hint>& hints);
    ~DialogBox();
    DialogBox(const DialogBox&) = delete;
    DialogBox& operator=(const DialogBox&) = delete;

    // Where the dialog draws. Call clear() before drawing it anew.
    const Rect& content() const { return content_; }
    void clear();

private:
    Screen& screen_;
    Canvas covered_;
    Rect content_;
};
