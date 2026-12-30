// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/screen.h"

#include "ui/text_layout.h"
#include "ui/theme.h"

#include <algorithm>

namespace {

constexpr int TITLE_HEIGHT = 32;
constexpr int HINTS_HEIGHT = 30;
constexpr int MARGIN = 16;

struct ButtonLook {
    const char* caption;
    Color color;
    Color captionColor;
};

ButtonLook lookOf(Button button)
{
    constexpr Color GRAY = 0x6A7390;
    constexpr Color DARK = 0x101010;
    constexpr Color LIGHT = 0xF4F4F4;

    switch (button) {
    case Button::A:            return {"A", 0x4FA83D, LIGHT};
    case Button::B:            return {"B", 0xC8372D, LIGHT};
    case Button::X:            return {"X", 0x2F6FC4, LIGHT};
    case Button::Y:            return {"Y", 0xE3B32B, DARK};
    case Button::White:        return {"", 0xF0F0F0, DARK};
    case Button::Black:        return {"", 0x050505, LIGHT};
    case Button::LeftTrigger:  return {"L", GRAY, LIGHT};
    case Button::RightTrigger: return {"R", GRAY, LIGHT};
    case Button::Start:        return {"\u25B8", GRAY, LIGHT};
    case Button::Back:         return {"\u25C2", GRAY, LIGHT};
    default:                   return {"+", GRAY, LIGHT};
    }
}

} // namespace

void Screen::show(const Rect& area)
{
    const std::vector<uint32_t> covered = canvas_.copyOf(DriveNotice::AREA);
    notice_.draw(canvas_);
    platform_.show(canvas_, area);
    canvas_.restore(DriveNotice::AREA, covered);
}

ButtonSet Screen::nextFrame(const Repetition& repetition)
{
    platform_.waitForNextFrame();

    if (notice_.update())
        show(DriveNotice::AREA);

    return buttons_.update(platform_.heldButtons(), repetition, platform_.milliseconds());
}

ButtonSet Screen::nextPress(const Repetition& repetition)
{
    ButtonSet pressed;
    while (pressed.isEmpty())
        pressed = nextFrame(repetition);

    return pressed;
}

void drawHints(Canvas& canvas, const Rect& area, const std::vector<Hint>& hints)
{
    constexpr int RADIUS = 8;
    constexpr int GAP_TO_TEXT = 5;
    constexpr int GAP_TO_NEXT = 14;

    int x = area.x;
    const int middle = area.y + area.height / 2;
    for (const Hint& hint : hints) {
        const ButtonLook look = lookOf(hint.button);
        canvas.drawDisc(x + RADIUS, middle, RADIUS, look.color);
        canvas.drawText(BODY_FONT, {x, area.y, 2 * RADIUS + 1, area.height}, look.captionColor, look.caption,
                        Align::Center);
        x += 2 * RADIUS + GAP_TO_TEXT;

        canvas.drawText(BODY_FONT, {x, area.y, 0, area.height}, theme::FAINT_TEXT, hint.action);
        x += BODY_FONT.widthOf(hint.action) + GAP_TO_NEXT;
    }
}

void fillActiveHeader(Canvas& canvas, const Rect& area)
{
    canvas.fill(area, theme::ACTIVE_HEADER);
    canvas.fill({area.x, area.bottom() - 1, area.width, 1}, theme::ACCENT);
}

int scrolledTo(int cursor, int firstVisible, int visibleCount, int count)
{
    const int lastStart = std::max(count - visibleCount, 0);
    return std::clamp(firstVisible, std::max(cursor - visibleCount + 1, 0), std::min(cursor, lastStart));
}

void drawScrollBar(Canvas& canvas, const Rect& list, int firstVisible, int visibleCount, int count)
{
    constexpr int SHORTEST_THUMB = 12;

    if (count <= visibleCount)
        return;

    const Rect track = {list.right() - SCROLL_BAR_WIDTH, list.y, SCROLL_BAR_WIDTH, list.height};
    const int thumbHeight = std::max(track.height * visibleCount / count, SHORTEST_THUMB);
    const int thumbY = track.y + int(int64_t(track.height - thumbHeight) * firstVisible / (count - visibleCount));

    canvas.fill(track, theme::TRACK);
    canvas.fill({track.x, thumbY, track.width, thumbHeight}, theme::ACCENT);
}

DialogBox::DialogBox(Screen& screen, const std::string& title, int contentWidth, int contentHeight,
                     const std::vector<Hint>& hints)
    : screen_(screen), covered_(screen.canvas())
{
    Rect box;
    box.width = contentWidth + 2 * MARGIN;
    box.height = TITLE_HEIGHT + MARGIN + contentHeight + MARGIN + HINTS_HEIGHT;
    box.x = (Canvas::WIDTH - box.width) / 2;
    box.y = (Canvas::HEIGHT - box.height) / 2;
    content_ = {box.x + MARGIN, box.y + TITLE_HEIGHT + MARGIN, contentWidth, contentHeight};

    Canvas& canvas = screen.canvas();
    canvas.darken();
    canvas.fill(box, theme::DIALOG);

    fillActiveHeader(canvas, {box.x, box.y, box.width, TITLE_HEIGHT});
    canvas.drawText(TITLE_FONT, {content_.x, box.y, contentWidth, TITLE_HEIGHT}, theme::ACTIVE_HEADER_TEXT,
                    fitText(TITLE_FONT, title, contentWidth));

    canvas.fill({box.x, box.bottom() - HINTS_HEIGHT, box.width, HINTS_HEIGHT}, theme::PANEL_HEADER);
    drawHints(canvas, {content_.x, box.bottom() - HINTS_HEIGHT, contentWidth, HINTS_HEIGHT}, hints);
    canvas.drawFrame(box, theme::BORDER);
}

DialogBox::~DialogBox()
{
    screen_.canvas() = std::move(covered_);
    screen_.show();
}

void DialogBox::clear()
{
    screen_.canvas().fill(content_, theme::DIALOG);
}
