// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/drive.h"

// "/Games/Halo" on "\Device\Harddisk0\Partition6" becomes
// "\Device\Harddisk0\Partition6\Games\Halo", in the kernel's character set.
std::string toKernelPath(const std::string& device, const std::string& path);

// A file system that the Xbox kernel mounts itself: the partitions of the
// internal hard drive (FATX) and game discs (XDVDFS, read-only).
//
// Talks to the kernel's NT interface directly rather than through nxdk's winapi
// layer, whose functions limit paths to 260 characters and lose error details.
class KernelVolume final : public Volume {
public:
    // `device` is a kernel path without a trailing backslash, such as
    // "\Device\Harddisk0\Partition1".
    static Status mount(const std::string& device, std::unique_ptr<Volume>& volume);

    // To be called when the disc is taken out. The kernel only knows the DVD drive, so
    // without this, the same object would go on with the next disc.
    void markAsRemoved() { isRemoved_ = true; }

    const char* fileSystemName() const override { return isDisc_ ? "XDVDFS" : "FATX"; }
    std::string label() const override { return {}; }
    Status checkWritable() const override { return isDisc_ ? Status::ReadOnly : Status::Ok; }
    const char* criticalReason(const std::string& path) override;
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
    KernelVolume(std::string device, bool isDisc) : device_(std::move(device)), isDisc_(isDisc) {}

    std::string kernelPath(const std::string& path) const { return toKernelPath(device_, path); }

    std::string device_;
    bool isDisc_;
    bool isSystemDrive_ = false;
    bool isRemoved_ = false;
    uint32_t bytesPerCluster_ = 0; // known after the first querySpace(), which mount() calls
};

// Mounts a KernelVolume and describes it.
Status openKernelDrive(const std::string& device, const std::string& name, const char* description, Drive& drive);
