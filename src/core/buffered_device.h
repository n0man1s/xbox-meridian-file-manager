// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/block_device.h"

#include <vector>

// Turns the many small, mostly sequential writes of a file system into few
// large ones. Each USB command costs about as much time as moving 4 KB, so this
// decides whether a flash drive with small clusters is usable.
//
// Adjacent writes are held back and joined until a non-adjacent write, a read of
// the same sectors or flush() sends them, so the order in which data reaches the
// disk never changes. If that fails, whichever request was the cause returns
// LostWrite, even if it was a read.
//
// Reads go straight on. Whoever makes them knows best how much belongs together:
// see BlockCache, and the FileReader of each file system.
class BufferedDevice final : public BlockDevice {
public:
    explicit BufferedDevice(std::shared_ptr<BlockDevice> device);

    uint32_t sectorSize() const override { return device_->sectorSize(); }
    uint64_t sectorCount() const override { return device_->sectorCount(); }
    bool isWritable() const override { return device_->isWritable(); }

    Status read(uint64_t sector, uint32_t count, void* buffer) override;
    Status write(uint64_t sector, uint32_t count, const void* buffer) override;
    Status flush() override;

private:
    Status sendPendingWrites();

    std::shared_ptr<BlockDevice> device_;
    std::vector<uint8_t> pendingData_; // of consecutive sectors
    uint64_t pendingSector_ = 0;       // the first of them
    uint32_t pendingCount_ = 0;
    uint32_t capacity_;                // in sectors
};
