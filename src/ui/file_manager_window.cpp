// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/file_manager_window.h"

#include "core/path.h"
#include "core/text_document.h"
#include "ui/format_drive.h"
#include "ui/keyboard_dialog.h"
#include "ui/operation_dialog.h"
#include "ui/text_editor.h"
#include "ui/text_layout.h"
#include "ui/theme.h"

#include <algorithm>
#include <map>

namespace {

using Kind = FilePanel::Item::Kind;

constexpr char APP_NAME[] = "Meridian File Manager";

// Longer ones are shortened, or the longest warning does not fit on the screen.
constexpr int QUESTION_FOLDER_WIDTH = 320;

// "“Halo”" or "3 items".
std::string describeItems(const std::vector<Entry>& items)
{
    return items.size() == 1 ? inQuotes(items[0].name) : formatCount(uint32_t(items.size()), "item", "items");
}

// "“xodash”, “xboxdash.xbe”, “fonts” and 2 more"
std::string listNames(const std::vector<Entry>& items)
{
    constexpr size_t MAX_NAMES = 3;
    std::string names;
    for (size_t i = 0; i < items.size() && i < MAX_NAMES; ++i)
        names += (i == 0 ? "" : ", ") + inQuotes(items[i].name);

    if (items.size() > MAX_NAMES)
        names += " and " + std::to_string(items.size() - MAX_NAMES) + " more";

    return names;
}

// "NTFS, GPT, 7.1 GB free of 7.4 GB"
std::string describeFacts(const Drive& drive)
{
    if (drive.isGettingReady())
        return "loading";

    std::string facts = drive.format;
    if (!drive.partitioning.empty())
        facts += ", " + drive.partitioning;

    if (!drive.volume)
        facts += ", cannot be opened";
    else if (!drive.volume->isWritable())
        facts += ", read-only";

    if (drive.hasSpace)
        facts += ", " + formatBytes(drive.space.freeBytes) + " free of " + formatBytes(drive.space.totalBytes);
    else if (!drive.space.isComplete)
        facts += ", counting free space";

    return facts;
}

bool canBeFormatted(const Drive& drive)
{
    return drive.disk.id != 0;
}

// Why a drive cannot be opened.
std::string describeProblem(const Drive& drive)
{
    if (drive.status != Status::Unsupported)
        return describe(drive.status);
    return canBeFormatted(drive) && drive.disk.isWritable ? "No supported file system. The menu can format this drive."
                                                          : "No supported file system";
}

Selection selectionOf(const FilePanel& panel)
{
    return {*panel.drive().volume, panel.folder(), panel.selection()};
}

} // namespace

void FileManagerWindow::run()
{
    updateDrives();

    while (!isLeaving_) {
        draw();
        screen_.show();

        ButtonSet pressed;
        while (pressed.isEmpty() && screen_.platform().drivesRevision() == shownDrivesRevision_)
            pressed = screen_.nextFrame();

        handle(pressed);
        updateDrives();
    }
}

// ---- Drawing ----------------------------------------------------------------

void FileManagerWindow::draw()
{
    constexpr int PANEL_GAP = 8;
    constexpr int DETAILS_HEIGHT = 24;
    constexpr Rect AREA = theme::SAFE_AREA;
    constexpr int PANEL_WIDTH = (AREA.width - PANEL_GAP) / 2;
    constexpr int PANEL_HEIGHT = AREA.height - DETAILS_HEIGHT - theme::HINTS_HEIGHT;

    Canvas& canvas = screen_.canvas();
    canvas.fill(Canvas::AREA, theme::BACKGROUND);

    for (int i = 0; i < 2; ++i)
        panels_[i].draw(canvas, {AREA.x + i * (PANEL_WIDTH + PANEL_GAP), AREA.y, PANEL_WIDTH, PANEL_HEIGHT},
                        i == activeIndex_);

    drawDetails({AREA.x, AREA.y + PANEL_HEIGHT, AREA.width, DETAILS_HEIGHT});

    const bool isDriveList = activePanel().isDriveList();
    std::vector<Hint> hints = {{Button::A, "Open"}, {Button::B, isDriveList ? "Exit" : "Up"}};
    if (!isDriveList)
        hints.push_back({Button::Y, "Mark"});

    hints.push_back({Button::White, "Menu"});
    drawHints(canvas, theme::HINTS_AREA, hints);
}

// Everything about the item under the cursor, whose name may not fit into the panel.
void FileManagerWindow::drawDetails(const Rect& area)
{
    const FilePanel::Item* item = activePanel().focusedItem();
    if (!item || item->kind == Kind::Parent)
        return;

    std::string name = item->entry.name;
    std::string facts;
    if (item->kind == Kind::Drive) {
        const Drive& drive = activePanel().focusedDrive();
        name = drive.title();
        facts = describeFacts(drive);
    } else {
        facts = formatDateTime(item->entry.modified);
        if (item->entry.attributes.readOnly)
            facts = "read-only  " + facts;
    }

    constexpr int GAP = 12;
    Rect line = area.inset(theme::PADDING, 0);
    Canvas& canvas = screen_.canvas();

    canvas.drawText(BODY_FONT, line, theme::FAINT_TEXT, facts, Align::Right);
    line.width -= BODY_FONT.widthOf(facts) + GAP;
    canvas.drawText(BODY_FONT, line, theme::TEXT, fitName(BODY_FONT, name, line.width));
}

// Shows drives that were plugged in and leaves drives that were removed.
void FileManagerWindow::updateDrives()
{
    const uint32_t revision = screen_.platform().drivesRevision();
    if (revision == shownDrivesRevision_)
        return;

    shownDrivesRevision_ = revision;
    const std::vector<Drive> drives = screen_.platform().drives();
    for (FilePanel& panel : panels_) {
        const auto shown = std::find_if(drives.begin(), drives.end(), [&panel](const Drive& drive) {
            return drive.volume && drive.volume == panel.drive().volume;
        });
        if (shown != drives.end())
            panel.updateDrive(*shown);
        else
            panel.showDrives(drives);
    }
}

// ---- Input ------------------------------------------------------------------

void FileManagerWindow::handle(ButtonSet pressed)
{
    FilePanel& panel = activePanel();
    if (pressed.has(Button::Up))
        panel.moveCursor(-1);

    if (pressed.has(Button::Down))
        panel.moveCursor(1);

    if (pressed.has(Button::LeftTrigger))
        panel.movePage(-1);

    if (pressed.has(Button::RightTrigger))
        panel.movePage(1);

    if (pressed.has(Button::Left))
        activeIndex_ = 0;

    if (pressed.has(Button::Right))
        activeIndex_ = 1;

    if (pressed.has(Button::A))
        openFocusedItem();
    else if (pressed.has(Button::B))
        goBack();
    else if (pressed.has(Button::Y))
        panel.toggleMark();
    else if (pressed.has(Button::White) || pressed.has(Button::X) || pressed.has(Button::Start))
        openMenu();
    else if (pressed.has(Button::Back))
        confirmExit();
}

void FileManagerWindow::goBack()
{
    if (activePanel().isDriveList())
        confirmExit();
    else
        openParent();
}

// For buttons that are easily pressed by mistake, unlike the command in the menu.
void FileManagerWindow::confirmExit()
{
    isLeaving_ = confirm(screen_, "Exit", "Exit to dashboard?", "Exit");
}

// ---- Moving around ----------------------------------------------------------

void FileManagerWindow::openFocusedItem()
{
    FilePanel& panel = activePanel();
    const FilePanel::Item* focused = panel.focusedItem();
    if (!focused)
        return;

    const FilePanel::Item item = *focused; // opening replaces the items of the panel
    switch (item.kind) {
    case Kind::Drive: {
        const Drive drive = panel.focusedDrive();
        if (!drive.volume) {
            showMessage(screen_, drive.title(), describeProblem(drive));
            break;
        }

        if (!openFolder(panel, drive, path::ROOT))
            break;

        const Status writable = drive.volume->checkWritable();
        const bool needsExplanation = writable != Status::Ok && writable != Status::ReadOnly; // unlike a disc
        if (needsExplanation)
            showMessage(screen_, drive.name + " read-only", describe(writable));

        break;
    }
    case Kind::Parent: openParent(); break;
    case Kind::Folder: openFolder(panel, panel.drive(), path::join(panel.folder(), item.entry.name)); break;
    case Kind::File:
        if (item.isProgram())
            launch(item.entry);
        else if (hasTextName(item.entry.name))
            editText(item.entry);
        else
            openMenu();

        break;
    }
}

bool FileManagerWindow::openFolder(FilePanel& panel, const Drive& drive, const std::string& folder,
                                   const std::string& focusName)
{
    const Drive openedDrive = drive; // may refer to the panel, which is about to change
    std::vector<Entry> entries;
    const auto list = [&openedDrive, &folder, &entries] { return openedDrive.volume->list(folder, entries); };
    if (!runJob("Cannot open folder", *openedDrive.volume, list))
        return false;

    panel.showFolder(openedDrive, folder, std::move(entries), focusName);
    return true;
}

void FileManagerWindow::openParent()
{
    FilePanel& panel = activePanel();
    if (path::isRoot(panel.folder())) {
        panel.showDrives(screen_.platform().drives());
        return;
    }

    const std::string folder = panel.folder();
    openFolder(panel, panel.drive(), path::parentOf(folder), path::nameOf(folder));
}

// Shows what is in the folder now. If it is gone, goes up to the nearest one that still exists.
void FileManagerWindow::reload(FilePanel& panel)
{
    if (panel.isDriveList())
        return;

    const Drive drive = panel.drive();
    std::string folder = panel.folder();
    std::vector<Entry> entries;

    const auto listNearest = [&drive, &folder, &entries] {
        Status status = drive.volume->list(folder, entries);
        while (status == Status::NotFound && !path::isRoot(folder)) {
            folder = path::parentOf(folder);
            status = drive.volume->list(folder, entries);
        }

        return status;
    };

    if (runJob("Cannot open folder", *drive.volume, listNearest))
        panel.showFolder(drive, folder, std::move(entries));
}

void FileManagerWindow::reloadBoth()
{
    updateDrives(); // leaves drives that are gone, which could not be listed anymore

    for (FilePanel& panel : panels_)
        reload(panel);
}

void FileManagerWindow::launch(const Entry& program)
{
    const FilePanel& panel = activePanel();
    if (panel.drive().kernelDevice.empty()) {
        showMessage(screen_, program.name, "Cannot launch from USB. Copy it to the hard drive first.");
        return;
    }

    Volume& volume = *panel.drive().volume;
    const std::string path = path::join(panel.folder(), program.name);

    ProgramInfo info;
    const auto read = [&volume, &path, &info] { return readProgramInfo(volume, path, info); };
    if (!runJob("Cannot launch " + inQuotes(program.name), volume, read))
        return;

    if (!info.isProgram) {
        showMessage(screen_, program.name, "Not an Xbox program");
        return;
    }

    if (confirmLaunch(screen_, program.name, info)) {
        screen_.platform().launch(panel.drive(), path);
        showMessage(screen_, program.name, "Cannot launch this program");
    }
}

void FileManagerWindow::editText(const Entry& file)
{
    const FilePanel& panel = activePanel();
    if (editTextFile(screen_, panel.drive(), path::join(panel.folder(), file.name)))
        reloadBoth();
}

// ---- Commands ---------------------------------------------------------------

void FileManagerWindow::openMenu()
{
    const FilePanel& panel = activePanel();
    std::string title = APP_NAME;
    std::vector<MenuItem> commands;
    if (panel.isDriveList()) {
        if (panel.focusedItem() && canBeFormatted(panel.focusedDrive())) {
            const Drive drive = panel.focusedDrive();
            commands.push_back({"Format " + drive.name, [this, drive] { formatDrive(screen_, drive); }});
        }
    } else {
        const std::vector<Entry> selection = panel.selection();
        title = selection.empty() ? panel.drive().name : describeItems(selection);
        commands = folderCommands();
    }

    commands.push_back({"Exit to dashboard", [this] { isLeaving_ = true; }});
    showMenu(screen_, fitName(TITLE_FONT, title, MENU_WIDTH), commands);
}

// What is possible at the moment in the folder that the active panel shows.
std::vector<MenuItem> FileManagerWindow::folderCommands()
{
    FilePanel& panel = activePanel();
    std::vector<MenuItem> commands;

    const auto add = [&commands](std::string caption, std::function<void()> run) {
        commands.push_back({std::move(caption), std::move(run)});
    };

    const std::vector<Entry> selection = panel.selection();
    const bool isWritable = panel.drive().volume->isWritable();
    const bool hasTarget = !otherPanel().isDriveList() && otherPanel().drive().volume->isWritable();

    if (!selection.empty() && hasTarget)
        add("Copy to " + describeOtherPanel(), [this] { transferSelection(false); });

    if (!selection.empty() && hasTarget && isWritable)
        add("Move to " + describeOtherPanel(), [this] { transferSelection(true); });

    if (selection.size() == 1 && isWritable)
        add("Rename", [this] { renameItem(); });

    if (!selection.empty() && isWritable)
        add(panel.hasMarks() ? "Delete marked files" : "Delete", [this] { deleteSelection(); });

    if (isWritable)
        add("New folder", [this] { createFolder(); });

    if (!selection.empty())
        add("Calculate size", [this] { measureSelection(); });

    if (selection.size() == 1 && !selection[0].isFolder && selection[0].size <= TextDocument::MAX_BYTES)
        add(isWritable ? "Edit as text" : "Show as text", [this, file = selection[0]] { editText(file); });

    add("Mark all", [&panel] { panel.markAll(true); });
    if (panel.hasMarks())
        add("Clear marks", [&panel] { panel.markAll(false); });

    add("Go to drives", [this, &panel] { panel.showDrives(screen_.platform().drives()); });
    return commands;
}

// "Right Panel (Xbox HDD)"
std::string FileManagerWindow::describeOtherPanel() const
{
    constexpr int MAX_NAME_WIDTH = 200; // the name of a drive can be longer than a menu is wide
    const int otherIndex = 1 - activeIndex_;
    const std::string side = otherIndex == 0 ? "Left" : "Right";
    return side + " Panel (" + fitName(BODY_FONT, panels_[otherIndex].drive().description, MAX_NAME_WIDTH) + ")";
}

// What the user has to know before the selection is taken from its place, or nothing if it is not critical.
std::string FileManagerWindow::warningAbout(const Selection& selection)
{
    std::map<std::string, std::vector<Entry>> itemsByReason;
    runAndWait(screen_, [&selection, &itemsByReason] {
        for (const Entry& item : selection.items) {
            if (const char* reason = selection.volume.criticalReason(path::join(selection.folder, item.name)))
                itemsByReason[reason].push_back(item);
        }
    });

    std::string warning;
    for (const auto& [reason, items] : itemsByReason)
        warning += listNames(items) + ": " + reason + "\n";

    return warning;
}

// Asks before the selection is taken from its place.
bool FileManagerWindow::confirmRemoval(const Selection& selection, const std::string& question, const char* action)
{
    const std::string warning = warningAbout(selection);
    return warning.empty() ? confirm(screen_, action, question, action)
                           : confirmCritical(screen_, warning, question, action);
}

void FileManagerWindow::transferSelection(bool isMove)
{
    const Selection selection = selectionOf(activePanel());
    const Drive target = otherPanel().drive();
    const std::string targetFolder = otherPanel().folder();

    const char* verb = isMove ? "Move" : "Copy";
    const std::string question = std::string(verb) + " " + describeItems(selection.items) + " to " + target.name
                               + fitPath(BODY_FONT, displayPath("", targetFolder), QUESTION_FOLDER_WIDTH) + "?";

    const bool isConfirmed = isMove ? confirmRemoval(selection, question, verb)
                                    : confirm(screen_, verb, question, verb);
    if (!isConfirmed)
        return;

    runOperation(verb, [&selection, &target, &targetFolder, isMove](FileOperation& operation) {
        return isMove ? operation.move(selection, *target.volume, targetFolder)
                      : operation.copy(selection, *target.volume, targetFolder);
    });
}

void FileManagerWindow::deleteSelection()
{
    const Selection selection = selectionOf(activePanel());
    if (confirmRemoval(selection, "Permanently delete " + describeItems(selection.items) + "?", "Delete"))
        runOperation("Delete", [&selection](FileOperation& operation) { return operation.remove(selection); });
}

void FileManagerWindow::renameItem()
{
    FilePanel& panel = activePanel();
    Volume& volume = *panel.drive().volume;
    const Selection selection = selectionOf(panel);
    const std::string oldName = selection.items[0].name;

    const std::string warning = warningAbout(selection);
    if (!warning.empty() && !confirmCritical(screen_, warning, "Rename " + inQuotes(oldName) + "?", "Rename"))
        return;

    std::string newName = oldName;
    if (!editName(screen_, "Rename", volume.nameRules(), newName) || newName == oldName)
        return;

    const std::string folder = panel.folder();
    const std::string oldPath = path::join(folder, oldName);
    const std::string newPath = path::join(folder, newName);

    const auto rename = [&volume, &oldPath, &newPath] { return volume.rename(oldPath, newPath); };
    if (!runJob("Cannot rename " + inQuotes(oldName), volume, rename))
        return;

    FilePanel& other = otherPanel();
    const bool isOtherInside = !other.isDriveList() && other.drive().volume.get() == &volume
                            && path::isSameOrInside(other.folder(), oldPath);
    if (isOtherInside)
        openFolder(other, other.drive(), path::followRename(other.folder(), oldPath, newPath));
    else
        reload(other);

    openFolder(panel, panel.drive(), folder, newName);
}

void FileManagerWindow::createFolder()
{
    FilePanel& panel = activePanel();
    Volume& volume = *panel.drive().volume;
    std::string name;
    if (!editName(screen_, "New folder", volume.nameRules(), name))
        return;

    const std::string folder = panel.folder();
    const auto create = [&volume, &folder, &name] { return volume.createFolder(path::join(folder, name)); };
    if (!runJob("Cannot create " + inQuotes(name), volume, create))
        return;

    reload(otherPanel());
    openFolder(panel, panel.drive(), folder, name);
}

void FileManagerWindow::measureSelection()
{
    FilePanel& panel = activePanel();
    const std::vector<Entry> items = panel.selection();
    std::vector<Measurement> measurements(items.size());

    OperationDialog dialog(screen_);
    const Status status = dialog.run("Calculate size", [&panel, &items, &measurements](OperationListener& listener) {
        FileOperation operation(listener);
        for (size_t i = 0; i < items.size(); ++i) {
            const Selection item = {*panel.drive().volume, panel.folder(), {items[i]}};
            if (const Status measured = operation.measure(item, measurements[i]); measured != Status::Ok)
                return measured;
        }

        return Status::Ok;
    });

    if (status == Status::Canceled)
        return;

    if (status != Status::Ok) {
        showMessage(screen_, "Cannot calculate size", describe(status));
        return;
    }

    Measurement total;
    for (size_t i = 0; i < items.size(); ++i) {
        panel.setMeasuredSize(items[i].name, measurements[i].bytes);
        total.files += measurements[i].files;
        total.folders += measurements[i].folders;
        total.bytes += measurements[i].bytes;
    }

    showMessage(screen_, "Size of " + describeItems(items),
                formatBytes(total.bytes) + ", " + formatCount(total.files, "file", "files") + ", "
                    + formatCount(total.folders, "folder", "folders"));
}

void FileManagerWindow::runOperation(const std::string& title, const std::function<Status(FileOperation&)>& operation)
{
    OperationDialog dialog(screen_);
    const Status status = dialog.run(title, [&operation](OperationListener& listener) {
        FileOperation fileOperation(listener);
        return operation(fileOperation);
    });

    if (status != Status::Ok && status != Status::Canceled)
        showMessage(screen_, title, describe(status));

    reloadBoth();
}

bool FileManagerWindow::runJob(const std::string& failureTitle, Volume& volume, const std::function<Status()>& job)
{
    Status status = Status::Ok;
    runAndWait(screen_, [&status, &volume, &job] {
        status = job();
        status = firstError(status, volume.settle());
    });

    if (status != Status::Ok)
        showMessage(screen_, failureTitle, describe(status));

    return status == Status::Ok;
}
