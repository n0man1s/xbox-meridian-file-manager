// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/ntfs_device.h"

#include <utility>

#include "core/ntfs_library.h"

namespace {

s64 fail(int error)
{
    errno = error;
    return -1;
}

int openDevice(ntfs_device* handle, int flags)
{
    if (flags == O_RDONLY)
        NDevSetReadOnly(handle);

    NDevSetOpen(handle);
    return 0;
}

int closeDevice(ntfs_device* handle)
{
    NDevClearOpen(handle);
    return 0;
}

// Only asks whether the disk is large enough, everything else is done by position.
s64 seekDevice(ntfs_device* handle, s64 offset, int)
{
    const bool exists = offset >= 0 && uint64_t(offset) < NtfsDevice::of(handle).cache().size();
    return exists ? offset : fail(EINVAL);
}

s64 readDevice(ntfs_device* handle, void* buffer, s64 count, s64 position)
{
    return NtfsDevice::of(handle).read(uint64_t(position), uint32_t(count), buffer) ? count : fail(EIO);
}

s64 writeDevice(ntfs_device* handle, const void* data, s64 count, s64 position)
{
    // The library only frees what it has saved. So a write counts as done, without being made,
    // when NtfsVolume accepts no more changes or has closed the handle.
    NtfsDevice& device = NtfsDevice::of(handle);
    if (!NDevOpen(handle) || device.cache().checkWritable() != Status::Ok)
        return count;

    return device.write(uint64_t(position), uint32_t(count), data) ? count : fail(EIO);
}

// NtfsVolume decides when changes are sent.
int syncDevice(ntfs_device* handle)
{
    NDevClearDirty(handle);
    return 0;
}

ntfs_device_operations makeOperations()
{
    ntfs_device_operations operations = {};
    operations.open = openDevice;
    operations.close = closeDevice;
    operations.seek = seekDevice;
    operations.pread = readDevice;
    operations.pwrite = writeDevice;
    operations.sync = syncDevice;
    return operations; // the others stay empty: only tools that format disks, or ask Linux about them, use them
}

} // namespace

ntfs_device* NtfsDevice::createHandle()
{
    static ntfs_device_operations operations = makeOperations();
    return ntfs_device_alloc("disk", 0, &operations, this);
}

NtfsDevice& NtfsDevice::of(ntfs_device* handle)
{
    return *static_cast<NtfsDevice*>(handle->d_private);
}

bool NtfsDevice::read(uint64_t position, uint32_t count, void* buffer)
{
    return note(cache_.read(position, count, buffer));
}

bool NtfsDevice::write(uint64_t position, uint32_t count, const void* data)
{
    return note(isWritingContents_ ? cache_.writeContents(position, count, data) : cache_.write(position, count, data));
}

bool NtfsDevice::note(Status status)
{
    if (status == Status::Ok)
        return true;

    lastError_ = status;

    if (status == Status::DeviceRemoved)
        cache_.refuseWrites(status); // there may be another card in the reader by now

    return false;
}

Status NtfsDevice::takeError()
{
    return std::exchange(lastError_, Status::Ok);
}
