// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/volume.h"

#include "core/path.h"

#include <algorithm>

Status FileReader::skip(uint64_t count)
{
    std::vector<uint8_t> buffer(size_t(std::min<uint64_t>(count, 64 * 1024)));
    while (count > 0) {
        uint32_t bytesRead = 0;
        const uint32_t wanted = uint32_t(std::min<uint64_t>(count, buffer.size()));
        if (const Status status = read(buffer.data(), wanted, bytesRead); status != Status::Ok)
            return status;
        if (bytesRead == 0)
            return Status::Corrupt; // the file is shorter than its size says

        count -= bytesRead;
    }

    return Status::Ok;
}

Status Volume::findUnusedPath(const std::string& path, std::string& unusedPath)
{
    Entry existing;
    Status status = Status::Ok;
    for (unsigned number = 2; status == Status::Ok; ++number) {
        const std::string name = makeNumberedName(path::nameOf(path), number, nameRules());
        unusedPath = path::join(path::parentOf(path), name);
        status = stat(unusedPath, existing);
    }

    return status == Status::NotFound ? Status::Ok : status;
}

Status Volume::checkRoomFor(uint64_t fileSize)
{
    if (fileSize > maxFileSize())
        return Status::FileTooLarge;

    SpaceInfo space;
    if (const Status status = querySpace(space); status != Status::Ok)
        return status;

    return fileSize > space.freeBytes ? Status::DiskFull : Status::Ok;
}

Status Volume::removeAnyway(const std::string& path)
{
    const Status status = remove(path);
    if (status != Status::AccessDenied)
        return status;

    if (const Status unprotected = setAttributes(path, {}); unprotected != Status::Ok)
        return unprotected;

    return remove(path);
}
