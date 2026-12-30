// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/buffered_device.h"

#include <cstring>
#include <utility>

namespace {
constexpr uint32_t BUFFER_BYTES = 64 * 1024;
}

BufferedDevice::BufferedDevice(std::shared_ptr<BlockDevice> device)
    : device_(std::move(device)), pendingData_(BUFFER_BYTES), capacity_(BUFFER_BYTES / device_->sectorSize())
{}

Status BufferedDevice::read(uint64_t sector, uint32_t count, void* buffer)
{
    const uint64_t pendingEnd = pendingSector_ + pendingCount_;
    if (pendingCount_ > 0 && sector < pendingEnd && pendingSector_ < sector + count) {
        if (const Status status = sendPendingWrites(); status != Status::Ok)
            return status;
    }

    return device_->read(sector, count, buffer);
}

Status BufferedDevice::write(uint64_t sector, uint32_t count, const void* buffer)
{
    const bool extendsPending = sector == pendingSector_ + pendingCount_ && pendingCount_ > 0
                             && pendingCount_ + count <= capacity_;
    if (!extendsPending) {
        if (const Status status = sendPendingWrites(); status != Status::Ok)
            return status;
        if (count >= capacity_)
            return device_->write(sector, count, buffer);

        pendingSector_ = sector;
    }

    const uint32_t bytesPerSector = sectorSize();
    std::memcpy(pendingData_.data() + size_t(pendingCount_) * bytesPerSector, buffer, size_t(count) * bytesPerSector);
    pendingCount_ += count;
    return pendingCount_ == capacity_ ? sendPendingWrites() : Status::Ok;
}

Status BufferedDevice::flush()
{
    if (const Status status = sendPendingWrites(); status != Status::Ok)
        return status;
    return device_->flush();
}

Status BufferedDevice::sendPendingWrites()
{
    if (pendingCount_ == 0)
        return Status::Ok;

    // Forget them even if this fails: the caller sees the error once, and later
    // requests must not trip over it again.
    const uint32_t count = std::exchange(pendingCount_, 0);
    const Status status = device_->write(pendingSector_, count, pendingData_.data());
    return status == Status::IoError ? Status::LostWrite : status;
}
