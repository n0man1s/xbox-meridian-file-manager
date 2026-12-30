// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <string_view>
#include <vector>

// Paths inside a volume are absolute UTF-8 strings with '/' separators: "/", "/Games/Halo".
namespace path {

inline const std::string ROOT = "/";

bool isRoot(const std::string& path);
std::string join(const std::string& folder, const std::string& name);
std::string parentOf(const std::string& path); // the parent of the root is the root
std::string nameOf(const std::string& path);   // empty for the root
std::vector<std::string> split(const std::string& path);

// Whether the path that join() makes with this name leads to the item. On a damaged drive, a name can be empty or
// contain a separator. Its path would lead to the folder itself, or to another item, which would then be deleted
// instead. So volumes do not list items with such names.
bool isUsableName(const std::string& name);

// These ignore upper and lower case, as FAT and NTFS do. FATX only does so for the letters
// of ASCII, so there they may take two folders for the same one, but never the other way around.
bool isSame(const std::string& left, const std::string& right);
bool isSameOrInside(const std::string& path, const std::string& folder); // anywhere below it
bool isInside(const std::string& path, const std::string& folder);       // without the folder itself

// The same for paths that text::foldCase() has made equal in case already.
bool isSameOrInsideFolded(std::string_view path, std::string_view folder);

// Where `path`, which is `from` or lies inside it, is found after `from` was renamed to `to`.
std::string followRename(const std::string& path, const std::string& from, const std::string& to);

} // namespace path
