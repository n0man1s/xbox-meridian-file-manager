// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/text_editor.h"

#include "core/critical_items.h"
#include "core/path.h"
#include "core/text.h"
#include "core/text_document.h"
#include "core/text_file.h"
#include "ui/dialogs.h"
#include "ui/keyboard_dialog.h"
#include "ui/text_layout.h"
#include "ui/theme.h"

#include <algorithm>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

namespace {

constexpr const char* TEXT_EXTENSIONS[] = {
    ".txt", ".ini",  ".cfg", ".conf", ".config", ".properties", ".inf", ".reg",  ".log", ".nfo", ".diz", ".md",
    ".xml", ".json", ".yml", ".yaml", ".toml",   ".csv",        ".htm", ".html", ".css", ".js",  ".py",  ".lua",
    ".bat", ".cmd",  ".sh",  ".m3u",  ".pls",    ".strm",       ".cut", ".cue",  ".sfv", ".md5", ".srt", ".po",
};
constexpr const char* UTF8_EXTENSIONS[] = {".xml", ".json", ".yml", ".yaml", ".toml"};

const std::string SIZE_LIMIT = formatBytes(TextDocument::MAX_BYTES) + " and " + std::to_string(TextDocument::MAX_LINES)
                             + " lines";

constexpr int HEADER_HEIGHT = 26;
constexpr int FOOTER_HEIGHT = 22;
constexpr int LINE_HEIGHT = 18; // that of BODY_FONT
constexpr int SCROLL_STEP = 48;

constexpr Rect AREA = theme::SAFE_AREA;
constexpr Rect HEADER = {AREA.x, AREA.y, AREA.width, HEADER_HEIGHT};
constexpr Rect LINES = {AREA.x, HEADER.bottom(), AREA.width,
                        AREA.height - HEADER_HEIGHT - FOOTER_HEIGHT - theme::HINTS_HEIGHT};
constexpr Rect FOOTER = {AREA.x, LINES.bottom(), AREA.width, FOOTER_HEIGHT};
constexpr int VISIBLE_LINES = LINES.height / LINE_HEIGHT;

template <size_t COUNT>
bool hasExtension(const std::string& fileName, const char* const (&extensions)[COUNT])
{
    return std::any_of(std::begin(extensions), std::end(extensions),
                       [&fileName](const char* extension) { return text::endsWithIgnoringCase(fileName, extension); });
}

// What to use for letters beyond ASCII in a text that has none so far. Programs of the Xbox itself expect Windows-1252.
Encoding usualEncodingOf(const std::string& path, const std::string& contents)
{
    if (!hasExtension(path, UTF8_EXTENSIONS))
        return Encoding::Windows1252;

    const bool isXml = contents.compare(0, 5, "<?xml") == 0;
    const std::string declaration = isXml ? text::foldCase(contents.substr(0, contents.find("?>"))) : "";
    const bool isDeclaredOtherwise = declaration.find("ENCODING=") != std::string::npos
                                  && declaration.find("UTF-8") == std::string::npos;
    return isDeclaredOtherwise ? Encoding::Windows1252 : Encoding::Utf8;
}

// Why the user has to be warned before the file is changed. Empty if there is no reason.
std::string warningAbout(Volume& volume, const std::string& path)
{
    if (const char* reason = findStartFileReason(path::nameOf(path)))
        return reason;
    if (const char* reason = volume.criticalReason(path))
        return std::string(reason) + ". Mistakes can make the Xbox unstable or keep it from starting.";
    return "";
}

class TextEditor {
public:
    TextEditor(Screen& screen, const Drive& drive, const std::string& path)
        : screen_(screen),
          driveName_(drive.name),
          volume_(drive.volume),
          path_(path),
          name_(inQuotes(path::nameOf(path))),
          file_(*volume_, path)
    {}

    // Reads the file. Tells the user and returns false if that is not possible.
    bool open()
    {
        std::string contents;
        Status status = Status::Ok;
        runAndWait(screen_, [this, &contents, &status] {
            status = file_.load(TextDocument::MAX_BYTES, contents);
            status = firstError(status, volume_->settle());
            warning_ = warningAbout(*volume_, path_);
            writable_ = file_.checkWritable();
        });

        if (status == Status::Ok)
            status = document_.load(contents, usualEncodingOf(path_, contents));

        if (status == Status::Ok)
            return true;

        std::string problem = describe(status);
        if (status == Status::FileTooLarge)
            problem = "Too large, the limit is " + SIZE_LIMIT;
        else if (status == Status::Unsupported)
            problem = "Not a text file, or UTF-16 (not supported)";

        showMessage(screen_, "Cannot open file", name_ + ": " + problem);
        return false;
    }

    // Runs until the user closes the editor.
    void run()
    {
        while (!isClosed_) {
            draw();
            handle(screen_.nextPress());
        }
    }

    bool hasTriedToSave() const { return hasTriedToSave_; }

private:
    // ---- Drawing ------------------------------------------------------------

    void draw()
    {
        Canvas& canvas = screen_.canvas();
        canvas.fill(Canvas::AREA, theme::BACKGROUND);
        canvas.fill(AREA, theme::PANEL);

        fillActiveHeader(canvas, HEADER);
        const Rect title = HEADER.inset(theme::PADDING, 0);
        canvas.drawText(BODY_FONT, title, theme::ACTIVE_HEADER_TEXT,
                        fitPath(BODY_FONT, displayPath(driveName_, path_), title.width));

        drawLines(canvas);
        drawFooter(canvas);
        screen_.show();
    }

    void drawLines(Canvas& canvas)
    {
        const int count = document_.lineCount();
        firstVisible_ = scrolledTo(cursor_, firstVisible_, VISIBLE_LINES, count);
        // Only as far as the line with the cursor goes, or others would look empty.
        scroll_ = std::clamp(scroll_, 0, std::max(BODY_FONT.widthOf(document_.line(cursor_)) - lineWidth(), 0));

        canvas.fill({LINES.x, LINES.y, numbersWidth(), LINES.height}, theme::PANEL_HEADER);
        for (int index = firstVisible_; index < std::min(firstVisible_ + VISIBLE_LINES, count); ++index) {
            const int y = LINES.y + (index - firstVisible_) * LINE_HEIGHT;
            drawLine(canvas, {LINES.x, y, LINES.width - SCROLL_BAR_WIDTH, LINE_HEIGHT}, index);
        }

        drawScrollBar(canvas, LINES, firstVisible_, VISIBLE_LINES, count);
    }

    void drawLine(Canvas& canvas, const Rect& row, int index) const
    {
        const bool hasCursor = index == cursor_;
        if (hasCursor)
            canvas.fill(row, theme::CURSOR);

        const Rect number = {row.x, row.y, numbersWidth() - theme::PADDING, row.height};
        canvas.drawText(BODY_FONT, number, hasCursor ? theme::CURSOR_TEXT : theme::FAINT_TEXT,
                        std::to_string(index + 1), Align::Right);

        const std::string line = document_.line(index);
        const Rect area = {row.x + numbersWidth() + theme::PADDING, row.y, lineWidth(), row.height};
        canvas.drawScrolledText(BODY_FONT, area, hasCursor ? theme::CURSOR_TEXT : theme::TEXT, line, scroll_);

        // Marks on both sides show where the line goes on.
        const Color markColor = hasCursor ? theme::CURSOR_TEXT : theme::ACCENT;
        const int width = BODY_FONT.widthOf(line);
        if (scroll_ > 0 && width > 0)
            canvas.drawText(BODY_FONT, {area.x - theme::PADDING, row.y, theme::PADDING, row.height}, markColor,
                            "\u2039", Align::Center);

        if (width - scroll_ > area.width)
            canvas.drawText(BODY_FONT, {area.right(), row.y, theme::PADDING, row.height}, markColor, "\u203A",
                            Align::Center);
    }

    void drawFooter(Canvas& canvas) const
    {
        canvas.fill({FOOTER.x, FOOTER.y, FOOTER.width, 1}, theme::BORDER);
        const Rect footer = FOOTER.inset(theme::PADDING, 0);
        canvas.drawText(BODY_FONT, footer, theme::FAINT_TEXT,
                        lineTitle() + " of " + std::to_string(document_.lineCount()));

        if (hasChanges_)
            canvas.drawText(BODY_FONT, footer, theme::ACCENT, "Not saved yet", Align::Right);
        else if (!isWritable())
            canvas.drawText(BODY_FONT, footer, theme::FAINT_TEXT, "Read-only", Align::Right);
        else if (hasTriedToSave_)
            canvas.drawText(BODY_FONT, footer, theme::FAINT_TEXT, "Saved", Align::Right);

        canvas.fill({AREA.x, FOOTER.bottom(), AREA.width, theme::HINTS_HEIGHT}, theme::BACKGROUND);
        std::vector<Hint> hints;
        if (isWritable())
            hints = {{Button::A, "Edit line"}, {Button::White, "Menu"}};

        hints.push_back({Button::B, "Close"});
        if (otherState_)
            hints.push_back({Button::Y, isUndone_ ? "Redo" : "Undo"});

        drawHints(canvas, theme::HINTS_AREA, hints);
    }

    // For the largest line number, so that the lines do not jump while scrolling.
    int numbersWidth() const { return BODY_FONT.widthOf(std::to_string(document_.lineCount())) + 2 * theme::PADDING; }
    int lineWidth() const { return LINES.width - SCROLL_BAR_WIDTH - numbersWidth() - 2 * theme::PADDING; }
    std::string lineTitle() const { return "Line " + std::to_string(cursor_ + 1); }

    // ---- Input --------------------------------------------------------------

    void handle(ButtonSet pressed)
    {
        if (pressed.has(Button::Up))
            moveCursor(-1);

        if (pressed.has(Button::Down))
            moveCursor(1);

        if (pressed.has(Button::LeftTrigger))
            moveCursor(-VISIBLE_LINES);

        if (pressed.has(Button::RightTrigger))
            moveCursor(VISIBLE_LINES);

        if (pressed.has(Button::Left))
            scroll_ -= SCROLL_STEP;

        if (pressed.has(Button::Right))
            scroll_ += SCROLL_STEP;

        if (pressed.has(Button::A))
            editCurrentLine();
        else if (pressed.has(Button::White) || pressed.has(Button::X) || pressed.has(Button::Start))
            showLineMenu();
        else if (pressed.has(Button::Y))
            undo();
        else if (pressed.has(Button::B) || pressed.has(Button::Back))
            close();
    }

    void moveCursor(int lines) { cursor_ = std::clamp(cursor_ + lines, 0, document_.lineCount() - 1); }

    // Always the same commands in the same places, even if one of them has nothing to do.
    void showLineMenu()
    {
        if (!mayChange())
            return;

        const std::string line = document_.line(cursor_);
        const std::vector<MenuItem> commands = {
            {"Edit line", [this] { editCurrentLine(); }},
            {"Copy line up", [this, &line] { insert(cursor_, line); }},
            {"Copy line down", [this, &line] { insert(cursor_ + 1, line); }},
            {"Move line up", [this] { moveCurrentLine(cursor_ - 1); }},
            {"Move line down", [this] { moveCurrentLine(cursor_ + 1); }},
            {"Add blank line above", [this] { insert(cursor_, ""); }},
            {"Add blank line below", [this] { insert(cursor_ + 1, ""); }},
            {"Delete line", [this] { removeCurrentLine(); }},
            {"Save", [this] { save(); }},
        };
        showMenu(screen_, lineTitle() + ": " + line, commands);
    }

    // ---- Changes ------------------------------------------------------------

    bool isWritable() const { return writable_ == Status::Ok; }

    // Has to be asked before every change. Warns the user about a critical file, but only once.
    bool mayChange()
    {
        if (!isWritable()) {
            const std::string advice = writable_ == Status::InvalidName ? ". Rename the file to edit it." : "";
            showMessage(screen_, "Read-only", describe(writable_) + advice);
            return false;
        }

        if (!warning_.empty() && confirmCritical(screen_, name_ + ": " + warning_ + "\n", "Edit this file?", "Edit"))
            warning_.clear();

        return warning_.empty();
    }

    void editCurrentLine()
    {
        if (!mayChange())
            return;

        std::string line = document_.line(cursor_);
        const std::string oldLine = line;
        const auto isAllowed = [this](char32_t character) { return document_.canHave(character); };
        if (editLine(screen_, lineTitle(), isAllowed, line) && line != oldLine)
            change(cursor_, [this, &line] { return document_.setLine(cursor_, line); });
    }

    void insert(int index, const std::string& line)
    {
        change(index, [this, index, &line] { return document_.insertLine(index, line); });
    }

    void moveCurrentLine(int target)
    {
        if (target >= 0 && target < document_.lineCount())
            change(target, [this, target] {
                document_.swapLines(cursor_, target);
                return true;
            });
    }

    void removeCurrentLine()
    {
        const bool isEmpty = document_.lineCount() == 1 && document_.line(0).empty();
        if (isEmpty) // Nothing is left to remove, and undo() should bring back more.
            return;

        const int lastLine = std::max(document_.lineCount() - 2, 0); // when the line is gone
        change(std::min(cursor_, lastLine), [this] {
            document_.removeLine(cursor_);
            return true;
        });
    }

    // Keeps a copy of the text for undo(), then changes the text with `apply` and moves the cursor. If the text would
    // become too large, `apply` has to return false, and everything stays as it was.
    void change(int newCursor, const std::function<bool()>& apply)
    {
        State oldState = {document_, cursor_, hasChanges_};

        if (!apply()) {
            showMessage(screen_, "Text is full", "The limit is " + SIZE_LIMIT);
            return;
        }

        otherState_ = std::move(oldState);
        isUndone_ = false;
        cursor_ = newCursor;
        hasChanges_ = true;
    }

    // Takes back the last change, or the last undoing.
    void undo()
    {
        if (!otherState_)
            return;

        std::swap(document_, otherState_->document);
        std::swap(cursor_, otherState_->cursor);
        std::swap(hasChanges_, otherState_->hasChanges);
        isUndone_ = !isUndone_;
    }

    // ---- Saving -------------------------------------------------------------

    // Returns false if the changes still are not on the drive. The user has been told why then.
    bool save()
    {
        if (!hasChanges_)
            return true;

        const std::string contents = document_.contents();
        const std::vector<Drive> drives = screen_.platform().drives();
        Status status = Status::Ok;
        runAndWait(screen_, [this, &contents, &drives, &status] {
            status = findDrive(drives);
            if (status != Status::Ok)
                return;

            status = file_.save(contents);
            status = firstError(status, volume_->settle());
        });

        hasTriedToSave_ = true;
        otherState_->hasChanges = true; // even after an error, as the old file may be gone

        if (status == Status::Ok) {
            hasChanges_ = false;
            return true;
        }

        showMessage(screen_, "Cannot save file", problemWithSaving(status));
        return false;
    }

    std::string problemWithSaving(Status status) const
    {
        const Status writable = volume_->checkWritable();
        const bool needsRepair = status != Status::NotReady && writable != Status::Ok
                              && writable != Status::ReadOnly; // like NTFS after an error

        const std::string inAgain = " it in again as " + driveName_ + " and save again. ";
        std::string problem = std::string(describe(status)) + ". ";
        if (status == Status::DeviceRemoved)
            problem += "Plug" + inAgain;
        else if (status == Status::FileChanged)
            problem += "Nothing was overwritten. To save, put the old file back on " + driveName_ + " first. ";
        else if (status == Status::NotEjected)
            problem += "Then plug" + inAgain;
        else if (needsRepair)
            problem += "Check and eject the drive in Windows, then plug" + inAgain;

        if (!file_.strandedPath().empty())
            problem += "If the file is missing on the drive, its text is in "
                     + inQuotes(path::nameOf(file_.strandedPath())) + ", maybe without your last changes. ";

        return problem + "Your changes are still in the editor.";
    }

    // A drive that was pulled out and plugged in again has a new volume. Another drive could have got the same name,
    // though, so the file has to be there as well. Only for the storage worker.
    Status findDrive(const std::vector<Drive>& drives)
    {
        const auto find = [&drives](const auto& isWanted) {
            return std::find_if(drives.begin(), drives.end(), isWanted);
        };
        if (find([this](const Drive& drive) { return drive.volume == volume_; }) != drives.end())
            return Status::Ok;

        const auto drive = find([this](const Drive& drive) { return drive.name == driveName_; });
        if (drive == drives.end()) {
            const bool isComing = find([](const Drive& drive) { return drive.isGettingReady(); }) != drives.end();
            return isComing ? Status::NotReady : Status::DeviceRemoved;
        }

        if (!drive->volume)
            return drive->status;

        const Status status = file_.continueOn(*drive->volume);
        if (status == Status::Ok)
            volume_ = drive->volume;

        return status;
    }

    void close()
    {
        if (!hasChanges_) {
            isClosed_ = true;
            return;
        }

        const int choice = choose(screen_, "Close", "Save changes to " + name_ + "?", {"Save", "Do not save"});
        isClosed_ = choice == 0 ? save() : choice == 1;
    }

    struct State {
        TextDocument document;
        int cursor;
        bool hasChanges;
    };

    Screen& screen_;
    const std::string driveName_;
    std::shared_ptr<Volume> volume_;
    const std::string path_;
    const std::string name_; // in quotes
    TextFile file_;

    Status writable_ = Status::Ok;
    std::string warning_; // empty if there is no reason for one, or once the user has seen it

    TextDocument document_;
    int cursor_ = 0;
    int firstVisible_ = 0;
    int scroll_ = 0; // how many pixels of the lines are hidden on the left

    bool hasChanges_ = false; // that are not on the drive
    std::optional<State> otherState_; // before the last change, or after it if it is undone
    bool isUndone_ = false;
    bool hasTriedToSave_ = false;
    bool isClosed_ = false;
};

} // namespace

bool hasTextName(const std::string& fileName)
{
    return hasExtension(fileName, TEXT_EXTENSIONS);
}

bool editTextFile(Screen& screen, const Drive& drive, const std::string& path)
{
    TextEditor editor(screen, drive, path);
    if (!editor.open())
        return false;

    editor.run();
    return editor.hasTriedToSave();
}
