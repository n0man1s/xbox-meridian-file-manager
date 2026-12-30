// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/file_panel.h"

#include "core/text.h"
#include "ui/icons.h"
#include "ui/screen.h"
#include "ui/text_layout.h"
#include "ui/theme.h"

#include <algorithm>

namespace {

using Item = FilePanel::Item;

constexpr int HEADER_HEIGHT = 26;
constexpr int SUMMARY_HEIGHT = 22;
constexpr int DRIVE_ROW_HEIGHT = 40; // two lines
constexpr int GAP = 6;               // between an icon, a name and what follows

bool isBefore(const Item& left, const Item& right)
{
    if (left.kind != right.kind)
        return left.kind < right.kind; // in the order of the enumeration: parent, folders, files
    return text::compareNaturally(left.entry.name, right.entry.name) < 0;
}

Icon iconOf(const Item& item)
{
    switch (item.kind) {
    case Item::Kind::Drive:  return Icon::Drive;
    case Item::Kind::Parent: return Icon::ParentFolder;
    case Item::Kind::Folder: return Icon::Folder;
    case Item::Kind::File:   break;
    }

    return item.isProgram() ? Icon::Program : Icon::File;
}

// Draws a word on a small plate, vertically centered in `area`, and returns where the next one may start.
int drawLabel(Canvas& canvas, const Rect& area, const std::string& word)
{
    constexpr int HEIGHT = 16;
    constexpr int INSET = 4;
    constexpr int GAP_TO_NEXT = 4;

    const Rect plate = {area.x, area.y + (area.height - HEIGHT) / 2, BODY_FONT.widthOf(word) + 2 * INSET, HEIGHT};
    canvas.fill(plate, theme::LABEL);
    canvas.drawText(BODY_FONT, plate.inset(INSET, 0), theme::LABEL_TEXT, word);
    return plate.right() + GAP_TO_NEXT;
}

} // namespace

bool FilePanel::Item::isProgram() const
{
    return kind == Kind::File && text::endsWithIgnoringCase(entry.name, ".xbe");
}

// ---- Contents ---------------------------------------------------------------

void FilePanel::showDrives(const std::vector<Drive>& drives)
{
    rememberCursor();

    std::string focusName;
    uint32_t focusedUsbDevice = 0;
    if (!isDriveList_) {
        focusName = drive_.name;
        cursor_ = 0;
    } else if (!items_.empty() && focusedDrive().name.empty())
        focusedUsbDevice = focusedDrive().usbDevice;

    isDriveList_ = true;
    drive_ = {};
    folder_.clear();
    listedDrives_ = drives;

    items_.clear();
    for (const Drive& drive : drives) {
        Item& item = items_.emplace_back();
        item.kind = Item::Kind::Drive;
        item.entry.name = drive.name;
    }

    placeCursor(focusName);

    if (focusedUsbDevice != 0) { // had no name to look for, and may have got one now
        const auto found = std::find_if(drives.begin(), drives.end(), [focusedUsbDevice](const Drive& drive) {
            return drive.usbDevice == focusedUsbDevice;
        });
        if (found != drives.end())
            cursor_ = int(found - drives.begin());
    }
}

void FilePanel::showFolder(const Drive& drive, const std::string& folder, std::vector<Entry> entries,
                           const std::string& focusName)
{
    rememberCursor();

    if (isDriveList_ || drive_.name != drive.name || folder_ != folder)
        cursor_ = 0;

    isDriveList_ = false;
    drive_ = drive;
    folder_ = folder;
    listedDrives_.clear();

    items_.clear();
    items_.reserve(entries.size() + 1);
    Item& parent = items_.emplace_back();
    parent.kind = Item::Kind::Parent;
    parent.entry.name = "..";

    for (Entry& entry : entries) {
        Item& item = items_.emplace_back();
        item.kind = entry.isFolder ? Item::Kind::Folder : Item::Kind::File;
        item.entry = std::move(entry);
    }

    std::sort(items_.begin(), items_.end(), isBefore);
    placeCursor(focusName);
}

void FilePanel::placeCursor(const std::string& focusName)
{
    const std::string wanted = focusName.empty() ? cursorHistory_[historyKey()] : focusName;
    const auto found = std::find_if(items_.begin(), items_.end(), [&wanted](const Item& item) {
        const bool hasName = !item.entry.name.empty(); // unlike a drive that is still getting ready
        return hasName && text::equalsIgnoringCase(item.entry.name, wanted);
    });

    // An item that is gone leaves the cursor in its place, for example after deleting.
    const int position = found != items_.end() ? int(found - items_.begin()) : cursor_;
    cursor_ = std::clamp(position, 0, std::max(int(items_.size()) - 1, 0));
}

std::string FilePanel::historyKey() const
{
    return drive_.name + folder_;
}

void FilePanel::rememberCursor()
{
    if (const Item* item = focusedItem())
        cursorHistory_[historyKey()] = item->entry.name;
}

std::string FilePanel::location() const
{
    return isDriveList_ ? "Drives" : displayPath(drive_.name, folder_);
}

const FilePanel::Item* FilePanel::focusedItem() const
{
    return items_.empty() ? nullptr : &items_[cursor_];
}

// ---- Cursor and marks -------------------------------------------------------

void FilePanel::moveCursor(int rows)
{
    const int count = int(items_.size());
    if (count > 0)
        cursor_ = (cursor_ + rows + count) % count;
}

void FilePanel::movePage(int pages)
{
    cursor_ = std::clamp(cursor_ + pages * visibleRows_, 0, std::max(int(items_.size()) - 1, 0));
}

void FilePanel::toggleMark()
{
    if (items_.empty() || !items_[cursor_].isFileOrFolder())
        return;

    items_[cursor_].isMarked = !items_[cursor_].isMarked;
    cursor_ = std::min(cursor_ + 1, int(items_.size()) - 1);
}

void FilePanel::markAll(bool isMarked)
{
    for (Item& item : items_)
        item.isMarked = isMarked && item.isFileOrFolder();
}

bool FilePanel::hasMarks() const
{
    return std::any_of(items_.begin(), items_.end(), [](const Item& item) { return item.isMarked; });
}

std::vector<Entry> FilePanel::selection() const
{
    std::vector<Entry> entries;
    for (const Item& item : items_) {
        if (item.isMarked)
            entries.push_back(item.entry);
    }

    if (const Item* item = focusedItem(); entries.empty() && item && item->isFileOrFolder())
        entries.push_back(item->entry);

    return entries;
}

void FilePanel::setMeasuredSize(const std::string& folderName, uint64_t size)
{
    for (Item& item : items_) {
        if (item.kind == Item::Kind::Folder && item.entry.name == folderName) {
            item.entry.size = size;
            item.isMeasured = true;
        }
    }
}

// ---- Drawing ----------------------------------------------------------------

void FilePanel::draw(Canvas& canvas, const Rect& area, bool isActive)
{
    constexpr RowColors COLORS = {theme::TEXT, theme::FAINT_TEXT, theme::MARKED_TEXT};
    constexpr RowColors CURSOR_COLORS = {theme::CURSOR_TEXT, theme::CURSOR_TEXT, theme::CURSOR_MARKED_TEXT};

    canvas.fill(area, theme::PANEL);

    const Rect header = {area.x, area.y, area.width, HEADER_HEIGHT};
    if (isActive)
        fillActiveHeader(canvas, header);
    else
        canvas.fill(header, theme::PANEL_HEADER);

    const Rect title = header.inset(theme::PADDING, 0);
    canvas.drawText(BODY_FONT, title, isActive ? theme::ACTIVE_HEADER_TEXT : theme::FAINT_TEXT,
                    fitPath(BODY_FONT, location(), title.width));

    const Rect list = {area.x, header.bottom(), area.width, area.height - HEADER_HEIGHT - SUMMARY_HEIGHT};
    visibleRows_ = list.height / rowHeight();
    firstVisible_ = scrolledTo(cursor_, firstVisible_, visibleRows_, int(items_.size()));
    const int rowCount = std::min(visibleRows_, int(items_.size()) - firstVisible_);
    for (int i = 0; i < rowCount; ++i) {
        const int index = firstVisible_ + i;
        const Rect row = {list.x, list.y + i * rowHeight(), list.width - SCROLL_BAR_WIDTH, rowHeight()};
        const bool hasCursor = index == cursor_;
        if (hasCursor)
            canvas.fill(row, isActive ? theme::CURSOR : theme::INACTIVE_CURSOR);

        const RowColors& colors = hasCursor && isActive ? CURSOR_COLORS : COLORS;
        if (isDriveList_)
            drawDrive(canvas, row, listedDrives_[index], colors);
        else
            drawItem(canvas, row, items_[index], colors);
    }

    drawScrollBar(canvas, list, firstVisible_, visibleRows_, int(items_.size()));

    const Rect footer = {area.x, area.bottom() - SUMMARY_HEIGHT, area.width, SUMMARY_HEIGHT};
    canvas.fill({footer.x, footer.y, footer.width, 1}, theme::BORDER);
    canvas.drawText(BODY_FONT, footer.inset(theme::PADDING, 0), theme::FAINT_TEXT, summary());

    if (!isDriveList_ && drive_.hasSpace) {
        const std::string space = formatBytes(drive_.space.freeBytes) + " free";
        canvas.drawText(BODY_FONT, footer.inset(theme::PADDING, 0), theme::FAINT_TEXT, space, Align::Right);
    }
}

int FilePanel::rowHeight() const
{
    return isDriveList_ ? DRIVE_ROW_HEIGHT : theme::ROW_HEIGHT;
}

void FilePanel::drawItem(Canvas& canvas, const Rect& row, const Item& item, const RowColors& colors) const
{
    Rect rest = row.inset(theme::PADDING, 0);
    drawIcon(canvas, rest, iconOf(item));
    rest.x += ICON_WIDTH + GAP;
    rest.width -= ICON_WIDTH + GAP;

    if (item.kind == Item::Kind::File || item.isMeasured) {
        const std::string size = formatBytes(item.entry.size);
        canvas.drawText(BODY_FONT, rest, item.isMarked ? colors.markedText : colors.faintText, size, Align::Right);
        rest.width -= BODY_FONT.widthOf(size) + GAP;
    }

    canvas.drawText(BODY_FONT, rest, item.isMarked ? colors.markedText : colors.text,
                    fitName(BODY_FONT, item.entry.name, rest.width));
}

// The name of the drive, and below it how it is formatted and what is free.
void FilePanel::drawDrive(Canvas& canvas, const Rect& row, const Drive& drive, const RowColors& colors) const
{
    const Rect content = row.inset(theme::PADDING, 1);
    drawIcon(canvas, content, Icon::Drive);

    Rect line = {content.x + ICON_WIDTH + GAP, content.y, content.width - ICON_WIDTH - GAP, content.height / 2};
    canvas.drawText(BODY_FONT, line, drive.volume ? colors.text : colors.faintText,
                    fitName(BODY_FONT, drive.title(), line.width));
    line.y += line.height;

    if (drive.isGettingReady()) {
        canvas.drawText(BODY_FONT, line, colors.faintText, "Loading\u2026");
        return;
    }

    Rect labels = line;
    labels.x = drawLabel(canvas, labels, drive.format);
    if (!drive.partitioning.empty())
        drawLabel(canvas, labels, drive.partitioning);

    std::string space;
    if (drive.hasSpace)
        space = formatBytes(drive.space.freeBytes) + " free";
    else if (!drive.space.isComplete)
        space = "counting\u2026";

    canvas.drawText(BODY_FONT, line, colors.faintText, space, Align::Right);
}

// "2 of 14 items, 3.1 MB" or "14 items, 10.2 MB". The size leaves out folders that have not been measured.
std::string FilePanel::summary() const
{
    if (isDriveList_)
        return formatCount(uint32_t(items_.size()), "drive", "drives");

    const bool countsMarkedOnly = hasMarks();
    uint32_t totalCount = 0;
    uint32_t count = 0;
    uint64_t bytes = 0;
    for (const Item& item : items_) {
        if (!item.isFileOrFolder())
            continue;

        ++totalCount;

        if (countsMarkedOnly && !item.isMarked)
            continue;

        ++count;
        bytes += item.entry.size;
    }

    std::string text = countsMarkedOnly ? std::to_string(count) + " of " : "";
    text += formatCount(totalCount, "item", "items");
    if (bytes > 0)
        text += ", " + formatBytes(bytes);

    return text;
}
