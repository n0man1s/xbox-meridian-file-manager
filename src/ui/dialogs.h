// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/program_info.h"
#include "ui/screen.h"

#include <functional>
#include <string>
#include <vector>

// Dialogs that keep the caller waiting until the user has answered.

void showMessage(Screen& screen, const std::string& title, const std::string& message);

// Returns true when the user presses A, false for B.
bool confirm(Screen& screen, const std::string& title, const std::string& message, const char* action);

constexpr char CRITICAL_TITLE[] = "Warning: critical files";

// The same for something that the user may regret. Pressing A repeatedly without reading is not enough here.
// `warning` consists of whole lines, each with a '\n' at its end. The question follows after an empty one.
bool confirmCritical(Screen& screen, const std::string& warning, const std::string& question, const char* action);

// Asks whether to launch a program, with the name and the picture that it brings with it, if it has them.
bool confirmLaunch(Screen& screen, const std::string& fileName, const ProgramInfo& program);

constexpr int NO_CHOICE = -1;
constexpr int MENU_WIDTH = 240; // of a menu without a message. More if an option needs it.

// Shows a list and returns the index of the chosen option, or NO_CHOICE when the user presses B.
int choose(Screen& screen, const std::string& title, const std::string& message,
           const std::vector<std::string>& options);

struct MenuItem {
    std::string caption;
    std::function<void()> run;
};

// Lets the user choose one of the items and runs it. A title that is too long loses its end.
void showMenu(Screen& screen, const std::string& title, const std::vector<MenuItem>& items);

// Runs `job` on the storage worker and returns when it is done. The screen
// stays alive meanwhile and asks for patience if it takes more than a moment.
void runAndWait(Screen& screen, const std::function<void()>& job);
