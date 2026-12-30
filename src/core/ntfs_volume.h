// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/ntfs_device.h"
#include "core/volume.h"

struct _ntfs_volume; // these two belong to NTFS-3G
struct _ntfs_inode;

// NTFS, on top of the library of NTFS-3G.
//
// A drive that Windows has not finished with, because it was pulled out or
// because Windows is only asleep, is opened for reading only.
//
// Every change is made in memory first and then sent to the disk as a whole. If
// a part of it is not possible, for example because the drive is full, the rest
// is taken back. Only what the cache has no room for has to be sent in several steps:
// a file in pieces all over the drive, or a large one whose clusters are smaller than
// the blocks of the cache, which then hold the ends of everything that is written.
//
// NTFS notes changes in a journal before it makes them. NTFS-3G does not write
// one, but the volume is marked while it is being changed, so that Windows checks
// it if the drive is pulled out.
class NtfsVolume final : public Volume {
public:
    static Status mount(std::shared_ptr<BlockDevice> device, std::unique_ptr<Volume>& volume);

    const char* fileSystemName() const override { return "NTFS"; }
    std::string label() const override;
    Status checkWritable() const override { return device_.cache().checkWritable(); }
    const NameRules& nameRules() const override { return WINDOWS_NAME_RULES; }
    uint64_t maxFileSize() const override;
    uint64_t spaceNeededFor(uint64_t fileSize) const override;
    uint64_t largestNeedFor(uint64_t fileSize) const override;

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

private:
    friend class NtfsFileReader;
    friend class NtfsFileWriter;

    // An open file or folder. Closing it saves what was changed about it. The
    // library keeps no track of them, so the same one must never be open twice.
    struct InodeCloser {
        void operator()(_ntfs_inode* inode) const;
    };

    using Inode = std::unique_ptr<_ntfs_inode, InodeCloser>;

    using Name = std::vector<uint16_t>;

    // Counting free clusters means reading one bit for each cluster of the drive,
    // which takes minutes on a large one. So it is done part by part.
    struct FreeSpace {
        // Free in each part. Before a part is counted, only those that were freed in it.
        std::vector<uint32_t> clusters;
        size_t countedParts = 0;

        bool isComplete() const { return countedParts == clusters.size(); }
        uint64_t countedClusters() const;
    };

    explicit NtfsVolume(std::shared_ptr<BlockDevice> disk) : device_(std::move(disk)) {}

    Status load();
    Status countNextPart();
    Status findSpace(uint64_t bytes);

    Status open(uint64_t reference, Inode& inode);
    Status open(const std::string& path, Inode& inode);
    Status openWithFolder(const std::string& path, Inode& folder, Inode& item);
    Status openTarget(const std::string& path, Inode& folder);
    Status lookUp(_ntfs_inode* folder, const std::string& name, uint64_t& reference);
    bool isSameOrInside(uint64_t folderNumber, std::string path);

    // Calls a function that changes something and closes all files and folders again.
    template <typename Function>
    Status change(Function function)
    {
        const Status begun = beginChange();
        return begun == Status::Ok ? finishChange(function()) : begun;
    }

    Status beginChange();
    Status finishChange(Status status);
    Status takeBackChange();
    Status giveUp(Status reason);
    Status setInUse(bool isInUse);

    // Parts of a change.
    Status create(const std::string& path, bool isFolder, Inode& item);
    Status makeRoomForName(_ntfs_inode* item, const Name& name);
    Status unlink(Inode item, Inode folder, const Name& name);

    // Why the library's last call has failed. The library tells that with errno, but not
    // always, so errno has to be set to 0 before each call. After a call that was meant
    // to change something, changeFailure() also has the whole change taken back.
    Status failure();
    Status changeFailure();

    NtfsDevice device_;
    std::shared_ptr<_ntfs_volume> volume_; // open files share it, because takeBackChange() loads another one
    FreeSpace freeSpace_;

    // About the change that is being made.
    FreeSpace freeSpaceBefore_;
    Status changeError_ = Status::Ok; // why it has to be taken back
};
