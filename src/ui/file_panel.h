// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/drive.h"
#include "ui/canvas.h"

#include <map>
#include <string>
#include <vector>

// One half of the file manager: a list of drives or the contents of a folder,
// with a cursor and marks. It only shows what it is given and never touches a drive.
class FilePanel {
public:
    struct Item {
        enum class Kind : uint8_t { Drive, Parent, Folder, File };

        Kind kind = Kind::File;
        Entry entry; // for drives only the name is set
        bool isMarked = false;
        bool isMeasured = false; // a folder whose entry.size has been calculated

        bool isFileOrFolder() const { return kind == Kind::File || kind == Kind::Folder; }
        bool isProgram() const; // an .xbe file
    };

    void showDrives(const std::vector<Drive>& drives);

    // Puts the cursor on `focusName`, or else where it was when this folder was last shown.
    void showFolder(const Drive& drive, const std::string& folder, std::vector<Entry> entries,
                    const std::string& focusName = {});

    // Takes over new facts about the drive that is shown, such as its free space.
    void updateDrive(const Drive& drive) { drive_ = drive; }

    bool isDriveList() const { return isDriveList_; }
    const Drive& drive() const { return drive_; } // only while a folder is shown
    const std::string& folder() const { return folder_; }

    // Null when the list is empty.
    const Item* focusedItem() const;
    const Drive& focusedDrive() const { return listedDrives_[cursor_]; } // only for a list of drives

    void moveCursor(int rows);
    void movePage(int pages);

    // Marks or unmarks the item under the cursor and goes on to the next one.
    void toggleMark();
    void markAll(bool isMarked);
    bool hasMarks() const;

    // The marked files and folders, or the one under the cursor when there are no marks.
    std::vector<Entry> selection() const;

    void setMeasuredSize(const std::string& folderName, uint64_t size);

    void draw(Canvas& canvas, const Rect& area, bool isActive);

private:
    struct RowColors {
        Color text;
        Color faintText;
        Color markedText;
    };

    void placeCursor(const std::string& focusName);
    void rememberCursor();
    std::string historyKey() const;

    std::string location() const; // "E:\Games" or "Drives"
    std::string summary() const;
    int rowHeight() const;
    void drawItem(Canvas& canvas, const Rect& row, const Item& item, const RowColors& colors) const;
    void drawDrive(Canvas& canvas, const Rect& row, const Drive& drive, const RowColors& colors) const;

    bool isDriveList_ = true;
    Drive drive_;
    std::string folder_;
    std::vector<Item> items_;
    std::vector<Drive> listedDrives_; // in a list of drives: one for each of items_

    int cursor_ = 0;
    int firstVisible_ = 0;
    int visibleRows_ = 1; // known after the first draw()
    std::map<std::string, std::string> cursorHistory_; // name under the cursor by location
};
