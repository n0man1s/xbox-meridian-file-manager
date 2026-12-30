// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/path.h"

#include "core/text.h"

#include <algorithm>

namespace path {

bool isRoot(const std::string& path)
{
    return path == ROOT;
}

std::string join(const std::string& folder, const std::string& name)
{
    return isRoot(folder) ? ROOT + name : folder + ROOT + name;
}

std::string parentOf(const std::string& path)
{
    const size_t separator = path.rfind('/');
    return separator == 0 || separator == std::string::npos ? ROOT : path.substr(0, separator);
}

std::string nameOf(const std::string& path)
{
    return path.substr(path.rfind('/') + 1);
}

std::vector<std::string> split(const std::string& path)
{
    std::vector<std::string> names;
    size_t start = 1;
    while (start < path.size()) {
        const size_t end = std::min(path.find('/', start), path.size());
        names.push_back(path.substr(start, end - start));
        start = end + 1;
    }

    return names;
}

bool isUsableName(const std::string& name)
{
    return !name.empty() && name.find('/') == std::string::npos;
}

bool isSame(const std::string& left, const std::string& right)
{
    return text::foldCase(left) == text::foldCase(right);
}

bool isSameOrInside(const std::string& path, const std::string& folder)
{
    return isSameOrInsideFolded(text::foldCase(path), text::foldCase(folder));
}

bool isInside(const std::string& path, const std::string& folder)
{
    return isSameOrInside(path, folder) && !isSame(path, folder);
}

bool isSameOrInsideFolded(std::string_view path, std::string_view folder)
{
    if (folder == ROOT)
        return true;
    if (path.substr(0, folder.size()) != folder)
        return false;
    return path.size() == folder.size() || path[folder.size()] == '/';
}

std::string followRename(const std::string& path, const std::string& from, const std::string& to)
{
    const std::vector<std::string> names = split(path);
    std::string result = to;
    for (size_t i = split(from).size(); i < names.size(); ++i)
        result = join(result, names[i]);

    return result;
}

} // namespace path
