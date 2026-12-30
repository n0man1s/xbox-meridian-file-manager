// SPDX-License-Identifier: GPL-3.0-or-later
#include "image_device.h"

#include "check.h"

#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/date_time.h"

DateTime currentDateTime()
{
    const std::time_t now = std::time(nullptr);
    std::tm local;
    localtime_r(&now, &local);
    return {uint16_t(local.tm_year + 1900), uint8_t(local.tm_mon + 1), uint8_t(local.tm_mday),
            uint8_t(local.tm_hour),         uint8_t(local.tm_min),     uint8_t(local.tm_sec)};
}

namespace {

constexpr size_t HOLE_BYTES = 4096;

bool isAllZero(const uint8_t* data, size_t size)
{
    return data[0] == 0 && std::memcmp(data, data + 1, size - 1) == 0;
}

} // namespace

ImageDevice::ImageDevice(const std::string& fileName, uint32_t sectorSize)
    : file_(::open(fileName.c_str(), O_RDWR)), sectorSize_(sectorSize)
{
    CHECK(file_ >= 0);
    struct stat info;
    CHECK(::fstat(file_, &info) == 0);
    sectorCount_ = uint64_t(info.st_size) / sectorSize_;
}

ImageDevice::~ImageDevice()
{
    ::close(file_);
}

Status ImageDevice::read(uint64_t sector, uint32_t count, void* buffer)
{
    if (const Status status = countRequest(); status != Status::Ok)
        return status;

    const size_t size = size_t(count) * sectorSize_;
    CHECK(sector + count <= sectorCount_);
    return ::pread(file_, buffer, size, off_t(sector * sectorSize_)) == ssize_t(size) ? Status::Ok : Status::IoError;
}

Status ImageDevice::write(uint64_t sector, uint32_t count, const void* buffer)
{
    if (const Status status = countRequest(); status != Status::Ok)
        return status;

    const size_t size = size_t(count) * sectorSize_;
    const off_t offset = off_t(sector * sectorSize_);
    CHECK(isWritable_);
    CHECK(sector + count <= sectorCount_);

    if (size >= HOLE_BYTES && isAllZero(static_cast<const uint8_t*>(buffer), size))
        return ::fallocate(file_, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, offset, off_t(size)) == 0
                 ? Status::Ok
                 : Status::IoError;

    return ::pwrite(file_, buffer, size, offset) == ssize_t(size) ? Status::Ok : Status::IoError;
}

Status ImageDevice::flush()
{
    return countRequest();
}

Status ImageDevice::countRequest()
{
    ++requestCount_;
    if (requestsLeft_ <= 0)
        return error_;

    --requestsLeft_;
    return Status::Ok;
}
