// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/block_device.h"

#include <array>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>

// A disk in memory that remembers all writes, fails on demand, and can start over.
class RamDisk final : public BlockDevice {
public:
    static constexpr uint32_t SECTOR_BYTES = 512;

    using Bytes = std::vector<uint8_t>;

    struct Write {
        uint64_t position;
        Bytes data;
    };

    explicit RamDisk(Bytes contents) : original_(std::make_shared<Bytes>(std::move(contents))) {}

    // Another disk that has the same contents now. That takes no time, however large they are.
    std::shared_ptr<RamDisk> copy() const { return std::shared_ptr<RamDisk>(new RamDisk(original_, changes_)); }

    uint32_t sectorSize() const override { return SECTOR_BYTES; }
    uint64_t sectorCount() const override { return original_->size() / SECTOR_BYTES; }
    bool isWritable() const override { return true; }

    Status read(uint64_t sector, uint32_t count, void* buffer) override
    {
        const bool hasDefect = defectiveSector_ >= sector && defectiveSector_ < sector + count;
        if (isFailing(false) || hasDefect)
            return hasDefect ? Status::IoError : error_;

        copyTo(sector, count, static_cast<uint8_t*>(buffer));
        return Status::Ok;
    }

    Status write(uint64_t sector, uint32_t count, const void* buffer) override
    {
        if (isFailing(true))
            return error_;

        const auto* const data = static_cast<const uint8_t*>(buffer);
        writes_.push_back({sector * SECTOR_BYTES, Bytes(data, data + count * SECTOR_BYTES)});

        for (uint32_t i = 0; i < count; ++i)
            std::memcpy(changes_[sector + i].data(), data + i * SECTOR_BYTES, SECTOR_BYTES);

        return Status::Ok;
    }

    Status flush() override { return isFailing(true) ? error_ : Status::Ok; }

    // Does again what was written to another disk.
    Status repeat(const Write& change)
    {
        return write(change.position / SECTOR_BYTES, uint32_t(change.data.size() / SECTOR_BYTES), change.data.data());
    }

    // The given request fails, and `count` - 1 behind it. After Status::DeviceRemoved, so do all others.
    void failAt(uint64_t request, Status error, uint64_t count = 1)
    {
        failingRequest_ = requestCount_ + request;
        failureCount_ = error == Status::DeviceRemoved ? UINT64_MAX : count;
        error_ = error;
        hasFailedToChange_ = false;
    }

    void stopFailing() { failingRequest_ = UINT64_MAX; }

    // This sector cannot be read anymore.
    void setDefect(uint64_t sector) { defectiveSector_ = sector; }

    void startOver()
    {
        changes_ = changesAtStart_;
        writes_.clear();
        stopFailing();
    }

    uint64_t requestCount() const { return requestCount_; }
    bool hasFailed() const { return requestCount_ > failingRequest_; } // since failAt()
    bool hasFailedToChange() const { return hasFailedToChange_; } // the same, but not counting reads
    const std::vector<Write>& writes() const { return writes_; }

    Bytes contents() const
    {
        Bytes contents(original_->size());
        copyTo(0, uint32_t(sectorCount()), contents.data());
        return contents;
    }

private:
    using Changes = std::map<uint64_t, std::array<uint8_t, SECTOR_BYTES>>; // by the number of the sector

    RamDisk(std::shared_ptr<const Bytes> original, const Changes& changes)
        : original_(std::move(original)), changesAtStart_(changes), changes_(changes)
    {}

    void copyTo(uint64_t sector, uint32_t count, uint8_t* buffer) const
    {
        std::memcpy(buffer, original_->data() + sector * SECTOR_BYTES, size_t(count) * SECTOR_BYTES);
        for (auto change = changes_.lower_bound(sector); change != changes_.end() && change->first < sector + count;
             ++change)
            std::memcpy(buffer + (change->first - sector) * SECTOR_BYTES, change->second.data(), SECTOR_BYTES);
    }

    bool isFailing(bool isChange)
    {
        const uint64_t request = requestCount_++;
        const bool isFailing = request >= failingRequest_ && request - failingRequest_ < failureCount_;
        hasFailedToChange_ |= isFailing && isChange;
        return isFailing;
    }

    std::shared_ptr<const Bytes> original_; // shared with all copies
    Changes changesAtStart_;
    Changes changes_;
    std::vector<Write> writes_;
    uint64_t requestCount_ = 0;
    uint64_t failingRequest_ = UINT64_MAX;
    uint64_t failureCount_ = 0;
    uint64_t defectiveSector_ = UINT64_MAX;
    Status error_ = Status::Ok;
    bool hasFailedToChange_ = false;
};

inline std::shared_ptr<RamDisk> loadImage(const std::string& image)
{
    std::ifstream file(image, std::ios::binary);
    return std::make_shared<RamDisk>(RamDisk::Bytes(std::istreambuf_iterator<char>(file), {}));
}
