// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "check.h"
#include "core/mount.h"

#include <algorithm>

// What most tests need: a disk image as a volume, and a look at what is on it.

// Mounts the only partition of a disk, in the same way as the app.
inline std::unique_ptr<Volume> mountImage(const std::shared_ptr<BlockDevice>& disk, PartitionScheme& scheme)
{
    std::vector<Partition> partitions;
    CHECK_OK(findPartitions(*disk, partitions, scheme));
    CHECK(partitions.size() == 1);

    FileSystemType type;
    std::unique_ptr<Volume> volume;
    CHECK_OK(mountPartition(disk, partitions[0], scheme, type, volume));
    return volume;
}

inline std::unique_ptr<Volume> mountImage(const std::shared_ptr<BlockDevice>& disk)
{
    PartitionScheme scheme;
    return mountImage(disk, scheme);
}

// Asks until all of the free space has been counted.
inline SpaceInfo querySpace(Volume& volume)
{
    SpaceInfo space;
    do
        CHECK_OK(volume.querySpace(space));
    while (!space.isComplete);

    return space;
}

inline bool contains(Volume& volume, const std::string& folder, const std::string& name)
{
    std::vector<Entry> entries;
    CHECK_OK(volume.list(folder, entries));
    return std::any_of(entries.begin(), entries.end(), [&name](const Entry& entry) { return entry.name == name; });
}

inline void writeText(Volume& volume, const std::string& path, const std::string& text,
                      const Attributes& attributes = {})
{
    std::unique_ptr<FileWriter> writer;
    CHECK_OK(volume.createFile(path, text.size(), writer));
    CHECK_OK(writer->write(text.data(), uint32_t(text.size())));
    CHECK_OK(writer->commit({2004, 6, 15, 12, 0, 0}, attributes));
}

inline std::string readText(Volume& volume, const std::string& path)
{
    std::unique_ptr<FileReader> reader;
    CHECK_OK(volume.openFile(path, reader));

    std::string text(size_t(reader->size()) + 1, '\0'); // one more, to notice a file that does not end where it should
    uint32_t count = 0;
    CHECK_OK(reader->read(text.data(), uint32_t(text.size()), count));
    text.resize(count);
    return text;
}
