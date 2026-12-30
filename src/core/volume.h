// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/date_time.h"
#include "core/name_rules.h"
#include "core/status.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct Attributes {
    bool readOnly = false;
    bool hidden = false;
    bool system = false;

    // The bits that DOS has chosen. All file systems and the kernel of the Xbox still use the same ones.
    static constexpr uint8_t READ_ONLY_BIT = 0x01;
    static constexpr uint8_t HIDDEN_BIT = 0x02;
    static constexpr uint8_t SYSTEM_BIT = 0x04;
    static constexpr uint8_t ALL_BITS = READ_ONLY_BIT | HIDDEN_BIT | SYSTEM_BIT;

    static Attributes fromBits(uint32_t bits)
    {
        return {(bits & READ_ONLY_BIT) != 0, (bits & HIDDEN_BIT) != 0, (bits & SYSTEM_BIT) != 0};
    }

    uint8_t toBits() const
    {
        return uint8_t((readOnly ? READ_ONLY_BIT : 0) | (hidden ? HIDDEN_BIT : 0) | (system ? SYSTEM_BIT : 0));
    }

    bool operator==(const Attributes& other) const
    {
        return readOnly == other.readOnly && hidden == other.hidden && system == other.system;
    }
};

// One file or folder as it appears in a listing.
struct Entry {
    std::string name;
    uint64_t size = 0;           // always 0 for folders
    uint64_t allocatedBytes = 0; // the space that removing the file gives back. Only stat() fills it in.
    DateTime modified;
    Attributes attributes;
    bool isFolder = false;
};

struct SpaceInfo {
    uint64_t totalBytes = 0;
    uint64_t freeBytes = 0;
    bool isComplete = true; // false: there may be more free space. The next query continues the count.
};

class FileReader {
public:
    virtual ~FileReader() = default;

    // The true size. The one in a listing can be out of date on NTFS.
    virtual uint64_t size() const = 0;

    // Fills `buffer` unless the file ends first. `bytesRead` is 0 at the end of the file.
    virtual Status read(void* buffer, uint32_t capacity, uint32_t& bytesRead) = 0;

    // Leaves the next `count` bytes out. There have to be as many.
    virtual Status skip(uint64_t count);
};

// Writes a new file from start to end. A writer that is destroyed without a
// successful commit() removes the unfinished file again.
class FileWriter {
public:
    virtual ~FileWriter() = default;

    virtual Status write(const void* data, uint32_t size) = 0;

    // Finishes the file, stamps it and returns once it is safely on the medium.
    virtual Status commit(const DateTime& modified, const Attributes& attributes) = 0;
};

// A mounted file system. Paths follow core/path.h. Implementations are not
// thread-safe: only the storage worker may use them, except for checkWritable()
// and what never changes, such as nameRules().
class Volume {
public:
    virtual ~Volume() = default;

    virtual const char* fileSystemName() const = 0;
    virtual std::string label() const = 0;
    virtual const NameRules& nameRules() const = 0;
    virtual uint64_t maxFileSize() const = 0;

    // The free space without which createFile() refuses a file. Some file systems want a reserve.
    virtual uint64_t spaceNeededFor(uint64_t fileSize) const { return fileSize; }

    // The free space with which a file certainly fits, if its folder has room for the name.
    virtual uint64_t largestNeedFor(uint64_t fileSize) const { return fileSize; }

    // Ok, or why nothing can be changed.
    virtual Status checkWritable() const = 0;
    bool isWritable() const { return checkWritable() == Status::Ok; }

    // Why the user has to be warned before this item is deleted, moved, renamed, replaced or edited,
    // without a period at the end. Null if there is no reason. See core/critical_items.h.
    virtual const char* criticalReason(const std::string&) { return nullptr; }

    virtual Status querySpace(SpaceInfo& space) = 0;
    virtual Status list(const std::string& folder, std::vector<Entry>& entries) = 0;
    virtual Status stat(const std::string& path, Entry& entry) = 0;

    virtual Status openFile(const std::string& path, std::unique_ptr<FileReader>& reader) = 0;

    // Fails with AlreadyExists rather than replacing anything. `expectedSize`
    // lets the file system reserve space up front.
    virtual Status createFile(const std::string& path, uint64_t expectedSize, std::unique_ptr<FileWriter>& writer) = 0;

    virtual Status createFolder(const std::string& path) = 0;

    // Removes a file or an empty folder. Fails with AccessDenied if it is read-only.
    virtual Status remove(const std::string& path) = 0;

    // Moves within the volume. May change only the case of a name.
    virtual Status rename(const std::string& from, const std::string& to) = 0;

    virtual Status setAttributes(const std::string& path, const Attributes& attributes) = 0;

    // To be called after a job, and before waiting for the user: brings the volume
    // into a state in which its drive can be pulled out without any consequences.
    // Has nothing to do, and returns Ok, if nothing can be changed anymore.
    virtual Status settle() { return Status::Ok; }

    // Finds a similar name in the same folder that nothing has yet.
    Status findUnusedPath(const std::string& path, std::string& unusedPath);

    // remove() for something that the user has agreed to lose: the read-only flag does not get in the way.
    Status removeAnyway(const std::string& path);

protected:
    // Whether there can be a new file of this size. For file systems that always know all of their free space.
    Status checkRoomFor(uint64_t fileSize);
};
