// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/status.h"

#include <cstdint>
#include <memory>

// A disk seen as an array of equally sized sectors.
class BlockDevice {
public:
    static constexpr uint32_t MAX_SECTOR_SIZE = 4096;

    virtual ~BlockDevice() = default;

    virtual uint32_t sectorSize() const = 0; // a power of two, from 512 to MAX_SECTOR_SIZE
    virtual uint64_t sectorCount() const = 0;
    virtual bool isWritable() const = 0;

    virtual Status read(uint64_t sector, uint32_t count, void* buffer) = 0;
    virtual Status write(uint64_t sector, uint32_t count, const void* buffer) = 0;

    // Returns once everything written so far has reached the medium.
    virtual Status flush() = 0;
};

// A contiguous slice of another device. Sector 0 is the first sector of the partition.
class PartitionDevice final : public BlockDevice {
public:
    PartitionDevice(std::shared_ptr<BlockDevice> disk, uint64_t firstSector, uint64_t sectorCount)
        : disk_(std::move(disk)), firstSector_(firstSector), sectorCount_(sectorCount)
    {}

    uint32_t sectorSize() const override { return disk_->sectorSize(); }
    uint64_t sectorCount() const override { return sectorCount_; }
    bool isWritable() const override { return disk_->isWritable(); }

    Status read(uint64_t sector, uint32_t count, void* buffer) override
    {
        return contains(sector, count) ? disk_->read(firstSector_ + sector, count, buffer) : Status::Corrupt;
    }

    Status write(uint64_t sector, uint32_t count, const void* buffer) override
    {
        return contains(sector, count) ? disk_->write(firstSector_ + sector, count, buffer) : Status::Corrupt;
    }

    Status flush() override { return disk_->flush(); }

private:
    bool contains(uint64_t sector, uint32_t count) const
    {
        return sector < sectorCount_ && count <= sectorCount_ - sector;
    }

    std::shared_ptr<BlockDevice> disk_;
    uint64_t firstSector_;
    uint64_t sectorCount_;
};

// A disk that can be taken away from its users, although they still hold on to it.
class DetachableDevice final : public BlockDevice {
public:
    explicit DetachableDevice(std::shared_ptr<BlockDevice> disk) : disk_(std::move(disk)) {}

    // From now on every request fails, as if the disk had been pulled out.
    void detach() { isDetached_ = true; }

    uint32_t sectorSize() const override { return disk_->sectorSize(); }
    uint64_t sectorCount() const override { return disk_->sectorCount(); }
    bool isWritable() const override { return disk_->isWritable(); }

    Status read(uint64_t sector, uint32_t count, void* buffer) override
    {
        return isDetached_ ? Status::DeviceRemoved : disk_->read(sector, count, buffer);
    }

    Status write(uint64_t sector, uint32_t count, const void* buffer) override
    {
        return isDetached_ ? Status::DeviceRemoved : disk_->write(sector, count, buffer);
    }

    Status flush() override { return isDetached_ ? Status::DeviceRemoved : disk_->flush(); }

private:
    std::shared_ptr<BlockDevice> disk_;
    bool isDetached_ = false;
};
