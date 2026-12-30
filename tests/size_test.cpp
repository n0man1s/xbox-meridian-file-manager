// SPDX-License-Identifier: GPL-3.0-or-later
//
// Checks drives of all sizes and files of more than 2 and 4 GB. The image must be
// filled by fill_drive in run.sh first, so that everything lands at the end of the drive.
//
// usage: size_test <image> <expected file system> <free bytes>

#include "check.h"
#include "image_device.h"
#include "volume_support.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace {

constexpr uint32_t BUFFER_BYTES = 128 * 1024; // half of what copying uses, so that both sizes are tested
constexpr uint64_t LARGE_FILE_BYTES = 5000000123;

// Large files consist of zeros, except that every megabyte starts with its position.
// check_large_file.py knows this, too.
void fillBuffer(std::vector<uint8_t>& buffer, uint64_t position)
{
    constexpr uint64_t MEGABYTE = 1024 * 1024;
    const uint64_t mark = position % MEGABYTE == 0 ? position : 0;
    std::memcpy(buffer.data(), &mark, sizeof mark);
}

void writeLargeFile(Volume& volume, const std::string& path, uint64_t size)
{
    std::unique_ptr<FileWriter> writer;
    CHECK_OK(volume.createFile(path, size, writer));
    std::vector<uint8_t> buffer(BUFFER_BYTES);
    for (uint64_t position = 0; position < size; position += BUFFER_BYTES) {
        fillBuffer(buffer, position);
        CHECK_OK(writer->write(buffer.data(), uint32_t(std::min<uint64_t>(BUFFER_BYTES, size - position))));
    }

    CHECK_OK(writer->commit({2005, 11, 22, 21, 34, 56}, {}));
}

void checkLargeFile(Volume& volume, const std::string& path, uint64_t size)
{
    Entry entry;
    CHECK_OK(volume.stat(path, entry));
    CHECK(entry.size == size);

    std::unique_ptr<FileReader> reader;
    CHECK_OK(volume.openFile(path, reader));

    std::vector<uint8_t> expected(BUFFER_BYTES);
    std::vector<uint8_t> buffer(BUFFER_BYTES);
    uint64_t position = 0;
    for (;;) {
        uint32_t count = 0;
        CHECK_OK(reader->read(buffer.data(), BUFFER_BYTES, count));
        if (count == 0)
            break;

        CHECK(count == std::min<uint64_t>(BUFFER_BYTES, size - position));
        fillBuffer(expected, position);
        CHECK(std::memcmp(buffer.data(), expected.data(), count) == 0);
        position += count;
    }

    CHECK(position == size);
}

bool isRoughly(uint64_t value, uint64_t expected)
{
    return value <= expected && value >= expected - expected / 50;
}

} // namespace

int main(int argumentCount, char** arguments)
{
    CHECK(argumentCount == 4);
    const auto device = std::make_shared<ImageDevice>(arguments[1]);
    const uint64_t deviceBytes = device->sectorCount() * device->sectorSize();
    const uint64_t expectedFree = std::strtoull(arguments[3], nullptr, 10);

    std::unique_ptr<Volume> volume = mountImage(device);
    CHECK(std::strcmp(volume->fileSystemName(), arguments[2]) == 0);

    SpaceInfo space = querySpace(*volume);
    CHECK(isRoughly(space.totalBytes, deviceBytes));
    CHECK(isRoughly(space.freeBytes, expectedFree));

    // Counting has shown where the free space is, so it must not be searched for on the whole drive again.
    CHECK_OK(volume->createFolder("/large"));
    std::unique_ptr<FileWriter> unfinished;
    const uint64_t requestsBefore = device->requestCount();
    CHECK_OK(volume->createFile("/large/first.bin", std::min(space.freeBytes / 2, volume->maxFileSize()), unfinished));

    const uint64_t requestCount = device->requestCount() - requestsBefore;
    std::printf("%llu requests to claim half of the free space\n", static_cast<unsigned long long>(requestCount));
    CHECK(requestCount < 150);

    unfinished.reset(); // removes the file
    CHECK(querySpace(*volume).freeBytes >= space.freeBytes - 1024 * 1024);

    const uint64_t largeSize = std::min({LARGE_FILE_BYTES, volume->maxFileSize(), space.freeBytes / 10 * 9});
    writeLargeFile(*volume, "/large/file.bin", largeSize);
    writeLargeFile(*volume, "/large/last.bin", space.freeBytes / 100);

    if (volume->maxFileSize() < LARGE_FILE_BYTES) {
        std::unique_ptr<FileWriter> writer;
        CHECK_STATUS(Status::FileTooLarge,
                     volume->createFile("/large/too large.bin", volume->maxFileSize() + 1, writer));
    }

    const SpaceInfo spaceAfterwards = querySpace(*volume);
    CHECK(spaceAfterwards.freeBytes <= space.freeBytes - largeSize);

    CHECK_OK(volume->settle());
    volume.reset();
    volume = mountImage(device);

    checkLargeFile(*volume, "/large/file.bin", largeSize);
    checkLargeFile(*volume, "/large/last.bin", space.freeBytes / 100);
    space = querySpace(*volume);
    CHECK(space.freeBytes == spaceAfterwards.freeBytes);

    std::printf("ok: %s, %llu bytes in one file\n", arguments[1], static_cast<unsigned long long>(largeSize));
}
