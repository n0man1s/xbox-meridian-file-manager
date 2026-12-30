// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/name_rules.h"
#include "ui/screen.h"

#include <functional>
#include <string>

// On-screen keyboard. It only writes what is allowed. These functions return false
// when the user gives up, and leave the text unchanged then.

// For the name of a file, folder or drive.
bool editName(Screen& screen, const std::string& title, const NameRules& nameRules, std::string& name);

// For a line of a text, which can also be empty and as long as the user likes.
bool editLine(Screen& screen, const std::string& title, std::function<bool(char32_t)> isAllowed, std::string& line);
