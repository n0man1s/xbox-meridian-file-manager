// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/volume.h"

// Passes everything on to another volume. Tests derive from it and change a few things.
class ForwardingVolume : public Volume {
public:
    explicit ForwardingVolume(Volume& volume) : volume_(volume) {}

    const char* fileSystemName() const override { return volume_.fileSystemName(); }
    std::string label() const override { return volume_.label(); }
    const NameRules& nameRules() const override { return volume_.nameRules(); }
    uint64_t maxFileSize() const override { return volume_.maxFileSize(); }
    uint64_t spaceNeededFor(uint64_t fileSize) const override { return volume_.spaceNeededFor(fileSize); }
    uint64_t largestNeedFor(uint64_t fileSize) const override { return volume_.largestNeedFor(fileSize); }
    Status checkWritable() const override { return volume_.checkWritable(); }
    const char* criticalReason(const std::string& path) override { return volume_.criticalReason(path); }
    Status querySpace(SpaceInfo& space) override { return volume_.querySpace(space); }

    Status list(const std::string& folder, std::vector<Entry>& entries) override
    {
        return volume_.list(folder, entries);
    }

    Status stat(const std::string& path, Entry& entry) override { return volume_.stat(path, entry); }

    Status openFile(const std::string& path, std::unique_ptr<FileReader>& reader) override
    {
        return volume_.openFile(path, reader);
    }

    Status createFile(const std::string& path, uint64_t expectedSize, std::unique_ptr<FileWriter>& writer) override
    {
        return volume_.createFile(path, expectedSize, writer);
    }

    Status createFolder(const std::string& path) override { return volume_.createFolder(path); }
    Status remove(const std::string& path) override { return volume_.remove(path); }
    Status rename(const std::string& from, const std::string& to) override { return volume_.rename(from, to); }

    Status setAttributes(const std::string& path, const Attributes& attributes) override
    {
        return volume_.setAttributes(path, attributes);
    }

    Status settle() override { return volume_.settle(); }

protected:
    Volume& volume_;
};
