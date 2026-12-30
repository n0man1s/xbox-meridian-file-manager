// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/block_device.h"
#include "core/volume.h"

extern "C" {
#include "ff.h"
}

// FAT12, FAT16, FAT32 and exFAT, on top of the FatFs library.
class FatVolume final : public Volume {
public:
    // Handles as many volumes at once as FatFs is configured for (FF_VOLUMES).
    static Status mount(std::shared_ptr<BlockDevice> device, std::unique_ptr<Volume>& volume);
    ~FatVolume() override;

    struct FormatOptions {
        bool isExFat;                    // otherwise FAT32
        uint32_t bytesPerCluster;
        uint32_t precedingSectors;       // in front of the volume, on the disk that it is on
        std::string label;               // only for FAT32's copy of it. setLabel() sets the one that counts.
        DateTime now;
    };

    // Writes an empty file system over a whole device, which nobody may have mounted. Only writes, and
    // with the same options always the same, so that a second run can check the first one.
    // Fails with Unsupported, before anything is written, if the device is too small or too large.
    static Status format(BlockDevice& device, const FormatOptions& options);

    // `label` has to follow FAT_LABEL_RULES or EXFAT_LABEL_RULES. Only for volumes that format() has made.
    Status setLabel(const std::string& label);

    const char* fileSystemName() const override;
    std::string label() const override { return label_; }
    Status checkWritable() const override { return device_->isWritable() ? Status::Ok : Status::ReadOnly; }
    const NameRules& nameRules() const override { return WINDOWS_NAME_RULES; }
    uint64_t maxFileSize() const override;

    Status querySpace(SpaceInfo& space) override;
    Status list(const std::string& folder, std::vector<Entry>& entries) override;
    Status stat(const std::string& path, Entry& entry) override;
    Status openFile(const std::string& path, std::unique_ptr<FileReader>& reader) override;
    Status createFile(const std::string& path, uint64_t expectedSize, std::unique_ptr<FileWriter>& writer) override;
    Status createFolder(const std::string& path) override;
    Status remove(const std::string& path) override;
    Status rename(const std::string& from, const std::string& to) override;
    Status setAttributes(const std::string& path, const Attributes& attributes) override;
    Status settle() override;

    // To be called with the result of every FatFs function that can write: translates it into
    // the device's own error where there was one, and cleans up behind a failed write.
    Status toStatus(FRESULT result);

    bool isExFat() const { return fileSystem_.fs_type == FS_EXFAT; }
    uint32_t lostWriteCount() const { return lostWriteCount_; }

private:
    FatVolume(std::shared_ptr<BlockDevice> device, int driveNumber);

    // FatFs addresses volumes by a drive number in front of the path: "3:/Games".
    std::string drivePath(const std::string& path) const;

    uint32_t bytesPerCluster() const;

    // FatFs reports a full drive and a full root folder as "access denied" when it creates an entry.
    Status toCreationStatus(FRESULT result);

    void dropTables();
    bool removeSecondName(const std::string& path, const std::string& secondPath);

    std::shared_ptr<BlockDevice> device_;
    int driveNumber_;
    std::string label_;
    uint32_t lostWriteCount_ = 0;
    FATFS fileSystem_ = {};
};
