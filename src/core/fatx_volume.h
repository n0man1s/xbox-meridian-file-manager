// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/fatx_table.h"
#include "core/volume.h"

#include <functional>

// One 64-byte directory entry, exactly as stored on disk.
#pragma pack(push, 1)
struct FatxDirectoryEntry {
    static constexpr uint32_t NAME_CAPACITY = 42;

    uint8_t nameLength; // or one of the markers in fatx_volume.cpp
    uint8_t attributes;
    char name[NAME_CAPACITY];
    uint32_t firstCluster;
    uint32_t size;

    // libfatx has the first two dates the other way round, but the files that games have saved show this order.
    uint16_t createdTime;
    uint16_t createdDate;
    uint16_t modifiedTime;
    uint16_t modifiedDate;
    uint16_t accessedTime;
    uint16_t accessedDate;
};
#pragma pack(pop)
static_assert(sizeof(FatxDirectoryEntry) == 64, "must match the disk format");

// The superblock of a memory unit counts larger sectors than that of a hard drive.
// Nothing in the superblock itself tells which of the two it belongs to.
enum class FatxMedium : uint8_t { HardDrive, MemoryUnit };

// The original Xbox file system, for memory units and Xbox-formatted USB drives.
// The console's own hard drive goes through the kernel instead.
class FatxVolume final : public Volume {
public:
    static Status mount(std::shared_ptr<BlockDevice> device, FatxMedium medium, std::unique_ptr<Volume>& volume);

    const char* fileSystemName() const override { return "FATX"; }
    std::string label() const override { return label_; }
    Status checkWritable() const override { return device_->isWritable() ? Status::Ok : Status::ReadOnly; }
    const NameRules& nameRules() const override { return FATX_NAME_RULES; }
    uint64_t maxFileSize() const override { return UINT32_MAX; }

    Status querySpace(SpaceInfo& space) override;
    Status list(const std::string& folder, std::vector<Entry>& entries) override;
    Status stat(const std::string& path, Entry& entry) override;
    Status openFile(const std::string& path, std::unique_ptr<FileReader>& reader) override;
    Status createFile(const std::string& path, uint64_t expectedSize, std::unique_ptr<FileWriter>& writer) override;
    Status createFolder(const std::string& path) override;
    Status remove(const std::string& path) override;
    Status rename(const std::string& from, const std::string& to) override;
    Status setAttributes(const std::string& path, const Attributes& attributes) override;

private:
    friend class FatxFileReader;
    friend class FatxFileWriter;

    // A directory entry together with its place on the disk, so that it can be updated.
    struct Location {
        FatxDirectoryEntry entry;
        uint64_t offset = 0;
    };

    // Called for every slot of a folder, in use or not. Returns false to stop.
    using SlotVisitor = std::function<bool(const Location& slot)>;

    FatxVolume(std::shared_ptr<BlockDevice> device, const FatxGeometry& geometry, std::string label);

    Status visitSlots(uint32_t folderCluster, const SlotVisitor& visit);
    Status visitEntries(uint32_t folderCluster, const SlotVisitor& visit); // skips unused slots
    Status findInFolder(uint32_t folderCluster, const std::string& name, Location& location);
    Status find(const std::string& path, Location& location);
    Status findFolder(const std::string& path, uint32_t& folderCluster);
    Status isFolderEmpty(uint32_t folderCluster, bool& isEmpty);

    Status insertEntry(uint32_t folderCluster, Location& location);
    Status createChainForFolder(uint32_t& cluster);
    Status writeEntry(const Location& location);
    Status deleteEntry(Location location);
    Status eraseEntry(const Location& location);
    Status flush();

    std::shared_ptr<BlockDevice> device_;
    FatxGeometry geometry_;
    FatxTable table_;
    std::string label_;
};
