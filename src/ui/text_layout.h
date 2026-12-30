// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/date_time.h"
#include "ui/font.h"

#include <string>
#include <vector>

// Shortens text that is wider than `width` and puts an ellipsis where something is missing.
std::string fitText(const Font& font, const std::string& text, int width); // keeps the start
std::string fitName(const Font& font, const std::string& name, int width); // keeps the start and the extension
std::string fitPath(const Font& font, const std::string& path, int width); // keeps the end

// Breaks text into lines at spaces and at '\n'. Words wider than a line are cut.
std::vector<std::string> wrapText(const Font& font, const std::string& text, int width);

// "E:" and "/Games/Halo" become "E:\Games\Halo", the way Xbox users write it.
std::string displayPath(const std::string& driveName, const std::string& path);

std::string inQuotes(const std::string& name); // "“Halo”"

std::string formatBytes(uint64_t bytes);          // "1.4 GB"
std::string formatDateTime(const DateTime& time); // "2004-11-09 18:30", empty if unknown
std::string formatDuration(uint32_t seconds);     // "2:05" or "1:02:05"
std::string formatCount(uint32_t count, const char* singular, const char* plural); // "1 file", "2 files"
