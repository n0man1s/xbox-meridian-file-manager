// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/block_cache.h"

// Remembers what was read in small pieces: the tables and folders of FAT and FATX.
//
// These file systems look through a whole folder for every name, several times for each
// file that is created. Without this, copying a file into a folder with 1000 others would
// take seconds, because each time the folder comes from the drive.
//
// Writes go straight on to the device, in their order.
class CachedDevice final : public BlockDevice {
public:
    explicit CachedDevice(std::shared_ptr<BlockDevice> device);

    uint32_t sectorSize() const override { return device_->sectorSize(); }
    uint64_t sectorCount() const override { return device_->sectorCount(); }
    bool isWritable() const override { return device_->isWritable(); }

    Status read(uint64_t sector, uint32_t count, void* buffer) override;
    Status write(uint64_t sector, uint32_t count, const void* buffer) override;
    Status flush() override;

private:
    // After an error it is not certain what is on the device.
    Status clearAfterError(Status status);

    std::shared_ptr<BlockDevice> device_;
    BlockCache cache_;
};
