// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/block_cache.h"

struct ntfs_device; // of NTFS-3G

// The disk as NTFS-3G sees it.
class NtfsDevice {
public:
    // 1 MB. A change to a drive rarely needs even half of it, apart from files in very many pieces
    // and from contents (see NtfsVolume).
    static constexpr uint32_t CACHE_BLOCKS = 256;

    explicit NtfsDevice(std::shared_ptr<BlockDevice> disk) : cache_(std::move(disk), CACHE_BLOCKS) {}
    NtfsDevice(const NtfsDevice&) = delete;
    NtfsDevice& operator=(const NtfsDevice&) = delete;

    // What NTFS-3G calls instead of a disk driver, or null without memory. Refers to
    // this object. Belongs to the caller until it is mounted, and then to the library.
    ntfs_device* createHandle();

    // The object that has created a handle.
    static NtfsDevice& of(ntfs_device* handle);

    BlockCache& cache() { return cache_; }
    const BlockCache& cache() const { return cache_; }

    // To be set while the library writes the contents of a new file.
    void setWritingContents(bool isWritingContents) { isWritingContents_ = isWritingContents; }

    // For the library. Both return whether it was possible, and takeError() tells why not.
    bool read(uint64_t position, uint32_t count, void* buffer);
    bool write(uint64_t position, uint32_t count, const void* data);

    // Remembers an error for takeError(). Returns whether there was none. A disk
    // that was removed accepts no more changes.
    bool note(Status status);

    // The last error since the previous call, or Ok. NTFS-3G itself reports broken
    // disks and damaged file systems in the same way, and carries on after some errors.
    Status takeError();

private:
    BlockCache cache_;
    Status lastError_ = Status::Ok;
    bool isWritingContents_ = false;
};
