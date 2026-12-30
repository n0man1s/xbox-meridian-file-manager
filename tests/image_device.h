// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/block_device.h"

#include <string>

// A disk image on the development machine. Blocks of zeros become holes in the
// image, so that huge files cost neither time nor space. Can be told to fail, to
// exercise error paths.
class ImageDevice final : public BlockDevice {
public:
    explicit ImageDevice(const std::string& fileName, uint32_t sectorSize = 512);
    ~ImageDevice() override;

    uint32_t sectorSize() const override { return sectorSize_; }
    uint64_t sectorCount() const override { return sectorCount_; }
    bool isWritable() const override { return isWritable_; }
    Status read(uint64_t sector, uint32_t count, void* buffer) override;
    Status write(uint64_t sector, uint32_t count, const void* buffer) override;
    Status flush() override;

    void setWritable(bool isWritable) { isWritable_ = isWritable; }

    // After this many more requests every request fails with `error`.
    void failAfter(int64_t requests, Status error)
    {
        requestsLeft_ = requests;
        error_ = error;
    }

    void stopFailing() { requestsLeft_ = INT64_MAX; }

    uint64_t requestCount() const { return requestCount_; }

private:
    Status countRequest();

    int file_;
    uint32_t sectorSize_;
    uint64_t sectorCount_;
    bool isWritable_ = true;
    int64_t requestsLeft_ = INT64_MAX;
    uint64_t requestCount_ = 0;
    Status error_ = Status::IoError;
};
