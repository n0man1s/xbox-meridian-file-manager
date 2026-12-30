// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/cached_device.h"

namespace {
// 1 MB if all of it is needed, enough for a folder with 5000 files that have long names. In a folder that does not
// fit, each file that is opened or created would have most of it read again, which takes seconds.
constexpr uint32_t BLOCK_COUNT = 256;
} // namespace

CachedDevice::CachedDevice(std::shared_ptr<BlockDevice> device)
    : device_(std::move(device)), cache_(device_, BLOCK_COUNT)
{}

Status CachedDevice::read(uint64_t sector, uint32_t count, void* buffer)
{
    const uint64_t bytes = uint64_t(count) * sectorSize();
    if (bytes <= BlockCache::BLOCK_BYTES) {
        const Status status = cache_.read(sector * sectorSize(), uint32_t(bytes), buffer);
        if (status != Status::IoError) // otherwise maybe only the sectors around these have a defect
            return clearAfterError(status);
    }

    return clearAfterError(device_->read(sector, count, buffer));
}

Status CachedDevice::write(uint64_t sector, uint32_t count, const void* buffer)
{
    cache_.update(sector * sectorSize(), count * sectorSize(), buffer);
    return clearAfterError(device_->write(sector, count, buffer));
}

Status CachedDevice::flush()
{
    return clearAfterError(device_->flush());
}

Status CachedDevice::clearAfterError(Status status)
{
    if (status != Status::Ok)
        cache_.clear();

    return status;
}
