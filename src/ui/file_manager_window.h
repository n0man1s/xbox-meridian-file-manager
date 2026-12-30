// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/file_operation.h"
#include "ui/dialogs.h"
#include "ui/file_panel.h"
#include "ui/screen.h"

#include <functional>
#include <string>
#include <vector>

// The main screen: two panels side by side, as in XBMC's file manager. Files
// are copied and moved from the active panel to the other one.
class FileManagerWindow {
public:
    explicit FileManagerWindow(Platform& platform) : screen_(platform) {}

    // Runs until the user goes back to the dashboard.
    void run();

private:
    FilePanel& activePanel() { return panels_[activeIndex_]; }
    FilePanel& otherPanel() { return panels_[1 - activeIndex_]; }

    void draw();
    void drawDetails(const Rect& area);
    void updateDrives();

    void handle(ButtonSet pressed);
    void goBack();
    void confirmExit();

    // Moving around
    void openFocusedItem();
    bool openFolder(FilePanel& panel, const Drive& drive, const std::string& folder, const std::string& focusName = {});
    void openParent();
    void reload(FilePanel& panel);
    void reloadBoth();
    void launch(const Entry& program);
    void editText(const Entry& file);

    // Commands of the menu
    void openMenu();
    std::vector<MenuItem> folderCommands();
    std::string describeOtherPanel() const;
    std::string warningAbout(const Selection& selection);
    bool confirmRemoval(const Selection& selection, const std::string& question, const char* action);
    void transferSelection(bool isMove);
    void deleteSelection();
    void renameItem();
    void createFolder();
    void measureSelection();

    void runOperation(const std::string& title, const std::function<Status(FileOperation&)>& operation);

    // Runs a short job with `volume` on the storage worker and tells the user if it fails.
    bool runJob(const std::string& failureTitle, Volume& volume, const std::function<Status()>& job);

    Screen screen_;
    FilePanel panels_[2];
    int activeIndex_ = 0;
    uint32_t shownDrivesRevision_ = 0;
    bool isLeaving_ = false; // the user has chosen to go back to the dashboard
};
