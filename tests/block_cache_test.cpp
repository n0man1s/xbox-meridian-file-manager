// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests the layers between a file system and the disk, without a file system: the cache of NTFS, and the buffers and
// the cache of the others.

#include "check.h"
#include "core/block_cache.h"
#include "core/buffered_device.h"
#include "core/cached_device.h"
#include "ram_disk.h"

#include <algorithm>
#include <functional>
#include <new>
#include <random>
#include <set>

// The cache asks for memory in this way, block by block. Everything else gets some at any time.
static bool isMemoryUsedUp = false;

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
    return isMemoryUsedUp ? nullptr : ::operator new[](size);
}

namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint32_t BLOCK_BYTES = BlockCache::BLOCK_BYTES;
constexpr uint32_t SECTORS_PER_BLOCK = BLOCK_BYTES / RamDisk::SECTOR_BYTES;
constexpr uint32_t BLOCK_COUNT = 256;
constexpr uint32_t DISK_BYTES = 1000 * BLOCK_BYTES + 1024; // several times the cache, and the last block is incomplete

// Sends random requests to a cache and to a simple model of it, which must always agree.
class RandomRequests {
public:
    explicit RandomRequests(unsigned seed) : random_(seed) {}

    void make(int count)
    {
        for (int i = 0; i < count; ++i) {
            const uint32_t position = upTo(DISK_BYTES - 1);
            const uint32_t size = std::min(upTo(4) == 0 ? upTo(200000) : upTo(5000), DISK_BYTES - position);

            switch (upTo(200)) {
            case 0: flush(); break;
            case 1:
            case 2: takeBack(); break;
            default:
                if (upTo(1) == 0)
                    read(upTo(1) == 0 ? position : position - position % RamDisk::SECTOR_BYTES, size);
                else
                    write(position, size, upTo(5) == 0);
            }
        }

        flush();
        std::printf("%d times taken back, %d times not\n", takenBack_, notTakenBack_);
        CHECK(takenBack_ > 20 && notTakenBack_ > 20);
    }

private:
    uint32_t upTo(uint32_t limit) { return std::uniform_int_distribution<uint32_t>(0, limit)(random_); }

    void read(uint32_t position, uint32_t size)
    {
        Bytes data(size);
        CHECK_OK(cache_.read(position, size, data.data()));
        CHECK(std::equal(data.begin(), data.end(), current_.begin() + position));
    }

    void write(uint32_t position, uint32_t size, bool isContents)
    {
        // Often much of it is the same as before.
        Bytes data(current_.begin() + position, current_.begin() + position + size);
        for (uint32_t i = 0; i < size; i += 1 + upTo(size / 2))
            data[i] = uint8_t(upTo(255));

        CHECK_OK(isContents ? cache_.writeContents(position, size, data.data())
                            : cache_.write(position, size, data.data()));
        std::copy(data.begin(), data.end(), current_.begin() + position);

        if (isContents) {
            const uint32_t firstWholeBlock = (position + BLOCK_BYTES - 1) / BLOCK_BYTES;
            for (uint32_t block = firstWholeBlock; block < (position + size) / BLOCK_BYTES; ++block)
                mayBeSent_.insert(block);
        }
    }

    void flush()
    {
        CHECK_OK(cache_.flush());
        CHECK(disk_->contents() == current_);
        flushed_ = current_;
        mayBeSent_.clear();
    }

    // Afterwards, only the contents of files may have reached the disk.
    void takeBack()
    {
        if (!cache_.takeBack()) {
            ++notTakenBack_;
            return;
        }

        ++takenBack_;
        current_ = disk_->contents();
        for (uint32_t start = 0; start < DISK_BYTES; start += BLOCK_BYTES) {
            const auto first = flushed_.begin() + start;
            const bool isSame = std::equal(first, first + std::min(BLOCK_BYTES, DISK_BYTES - start),
                                           current_.begin() + start);
            CHECK(isSame || mayBeSent_.count(start / BLOCK_BYTES));
        }

        flushed_ = current_;
        read(0, DISK_BYTES);
    }

    std::mt19937 random_;
    std::shared_ptr<RamDisk> disk_ = std::make_shared<RamDisk>(Bytes(DISK_BYTES));
    BlockCache cache_{disk_, BLOCK_COUNT};
    Bytes current_ = Bytes(DISK_BYTES); // what the cache has to show
    Bytes flushed_ = Bytes(DISK_BYTES); // the same at the last flush
    std::set<uint32_t> mayBeSent_; // blocks that were completely filled with contents since then
    int takenBack_ = 0;
    int notTakenBack_ = 0;
};

// Every change is sent once, in the order of the first changes but together with its
// neighbors, and only the sectors that differ.
void testOrderOfChanges()
{
    const auto disk = std::make_shared<RamDisk>(Bytes(DISK_BYTES));
    BlockCache cache(disk, BLOCK_COUNT);
    const Bytes block(BLOCK_BYTES, 7);

    CHECK_OK(cache.write(20 * BLOCK_BYTES, 4, "last"));
    CHECK_OK(cache.write(11 * BLOCK_BYTES, BLOCK_BYTES, block.data()));
    CHECK_OK(cache.write(30 * BLOCK_BYTES, 1, "c"));
    CHECK_OK(cache.write(10 * BLOCK_BYTES + 1000, 2, "ab"));
    CHECK_OK(cache.write(20 * BLOCK_BYTES, 5, "again"));
    CHECK(disk->writes().empty());

    CHECK_OK(cache.flush());
    CHECK(disk->writes().size() == 3);
    CHECK(disk->writes()[0].position == 20 * BLOCK_BYTES && disk->writes()[0].data.size() == 512);
    CHECK(disk->writes()[1].position == 10 * BLOCK_BYTES + 512
          && disk->writes()[1].data.size() == 2 * BLOCK_BYTES - 512);
    CHECK(disk->writes()[2].position == 30 * BLOCK_BYTES && disk->writes()[2].data.size() == 512);

    const uint64_t requestsBefore = disk->requestCount();
    CHECK_OK(cache.flush());
    CHECK_OK(cache.write(11 * BLOCK_BYTES, BLOCK_BYTES, block.data())); // nothing new
    CHECK_OK(cache.flush());
    CHECK(disk->requestCount() == requestsBefore);
}

constexpr uint32_t DEFECTIVE_BLOCK = 100;

std::shared_ptr<RamDisk> createDiskWithDefect()
{
    Bytes contents(DISK_BYTES);
    for (uint32_t i = 0; i < DISK_BYTES; ++i)
        contents[i] = uint8_t(i / BLOCK_BYTES);

    const auto disk = std::make_shared<RamDisk>(contents);
    disk->setDefect(DEFECTIVE_BLOCK * SECTORS_PER_BLOCK + 3);
    return disk;
}

// A defect must not keep its neighbors from being read, nor cost many failing requests.
void readAroundDefect(const RamDisk& disk, const std::function<Status(uint32_t block, uint8_t* buffer)>& readBlock)
{
    for (uint32_t block = 70; block < 130; ++block) {
        uint8_t buffer[BLOCK_BYTES];
        CHECK_STATUS(block == DEFECTIVE_BLOCK ? Status::IoError : Status::Ok, readBlock(block, buffer));
        CHECK(block == DEFECTIVE_BLOCK || (buffer[0] == block && buffer[BLOCK_BYTES - 1] == block));
    }

    std::printf("%llu requests around a defect\n", static_cast<unsigned long long>(disk.requestCount()));
    CHECK(disk.requestCount() <= 25);
}

void testDefect()
{
    const auto disk = createDiskWithDefect();
    BlockCache cache(disk, BLOCK_COUNT);
    readAroundDefect(
        *disk, [&](uint32_t block, uint8_t* buffer) { return cache.read(block * BLOCK_BYTES, BLOCK_BYTES, buffer); });
    CHECK_OK(cache.checkWritable());

    // What is far away from the defect is still read in large pieces.
    const uint64_t requestsBefore = disk->requestCount();
    for (uint32_t block = 10; block < 74; ++block) {
        uint8_t buffer[BLOCK_BYTES];
        CHECK_OK(cache.read(block * BLOCK_BYTES, BLOCK_BYTES, buffer));
    }

    CHECK(disk->requestCount() - requestsBefore <= 8);
}

// While the cluster of a folder is read, nothing of the next one is fetched. The defect there would show it.
void testReadingCluster()
{
    constexpr uint32_t BLOCKS_PER_CLUSTER = 8;
    const auto disk = createDiskWithDefect();
    BlockCache cache(disk, BLOCK_COUNT);
    for (uint32_t block = DEFECTIVE_BLOCK - BLOCKS_PER_CLUSTER; block < DEFECTIVE_BLOCK; ++block) {
        uint8_t buffer[BLOCK_BYTES];
        CHECK_OK(cache.read(block * BLOCK_BYTES, BLOCK_BYTES, buffer));
    }

    CHECK(disk->requestCount() == 4); // for 1, 1, 2 and 4 blocks
}

// Only the sector with the defect is lost, not the others of its block.
void testDefectOfCachedDevice()
{
    CachedDevice device(std::make_shared<BufferedDevice>(createDiskWithDefect()));
    int defects = 0;
    for (uint32_t sector = 90 * SECTORS_PER_BLOCK; sector < 110 * SECTORS_PER_BLOCK; ++sector) {
        uint8_t buffer[RamDisk::SECTOR_BYTES] = {};
        const Status status = device.read(sector, 1, buffer);
        CHECK(status == Status::IoError || buffer[0] == sector / SECTORS_PER_BLOCK);
        defects += status != Status::Ok;
    }

    CHECK(defects == 1);
}

// What the other file systems read must be what they have written, also if the disk refuses some of it.
void testCachedDevice()
{
    constexpr uint32_t SECTOR_COUNT = DISK_BYTES / RamDisk::SECTOR_BYTES;
    std::mt19937 random(1);
    const auto upTo = [&random](uint32_t limit) { return std::uniform_int_distribution<uint32_t>(0, limit)(random); };

    const auto disk = std::make_shared<RamDisk>(Bytes(DISK_BYTES));
    CachedDevice device(std::make_shared<BufferedDevice>(disk));
    Bytes expected(DISK_BYTES);
    int failures = 0;
    uint32_t end = 0;
    for (int i = 0; i < 100000; ++i) {
        const bool continuesLastRequest = end < SECTOR_COUNT && upTo(3) != 0;
        const uint32_t sector = continuesLastRequest ? end : upTo(SECTOR_COUNT - 1);
        const uint32_t count = std::min(1 + (upTo(3) == 0 ? upTo(200) : upTo(7)), SECTOR_COUNT - sector);
        end = sector + count;

        Bytes data(count * RamDisk::SECTOR_BYTES);
        const auto place = expected.begin() + sector * RamDisk::SECTOR_BYTES;

        if (upTo(1000) == 0)
            disk->failAt(upTo(3), Status::IoError);

        Status status;
        if (upTo(1) == 0) {
            status = device.read(sector, count, data.data());
            CHECK(status != Status::Ok || std::equal(data.begin(), data.end(), place));
        } else {
            std::generate(data.begin(), data.end(), [&] { return uint8_t(random()); });
            status = device.write(sector, count, data.data());
            std::copy(data.begin(), data.end(), place);
        }

        if (upTo(500) == 0 && status == Status::Ok)
            status = device.flush();

        if (status != Status::Ok) {
            // From here on the disk decides, but it must be known what it has.
            ++failures;
            disk->stopFailing();
            CHECK_OK(device.flush());
            expected = disk->contents();
        }
    }

    CHECK_OK(device.flush());
    CHECK(expected == disk->contents());
    std::printf("%d failures of a cached device\n", failures);
    CHECK(failures > 20);
}

// After a failure nothing more is written, and what is read is what the disk has.
void testFailingFlush()
{
    for (const uint64_t failingRequest : {0, 1, 2}) { // two writes and the flush of the disk itself
        const auto disk = std::make_shared<RamDisk>(Bytes(DISK_BYTES));
        BlockCache cache(disk, BLOCK_COUNT);
        uint8_t bytes[2] = {};

        CHECK_OK(cache.read(0, 1, bytes));
        CHECK_OK(cache.read(10 * BLOCK_BYTES, 1, bytes));
        CHECK_OK(cache.write(0, 1, "x"));
        CHECK_OK(cache.write(10 * BLOCK_BYTES, 1, "y"));

        disk->failAt(failingRequest, Status::IoError);
        CHECK_STATUS(Status::IoError, cache.flush());

        CHECK_STATUS(Status::IoError, cache.checkWritable());
        CHECK_STATUS(Status::IoError, cache.write(0, 1, "z"));
        CHECK_STATUS(Status::IoError, cache.flush());
        CHECK(!cache.takeBack()); // a part may have arrived
        CHECK(disk->writes().size() == failingRequest);

        CHECK_OK(cache.read(0, 1, &bytes[0]));
        CHECK_OK(cache.read(10 * BLOCK_BYTES, 1, &bytes[1]));
        CHECK(bytes[0] == disk->contents()[0] && bytes[1] == disk->contents()[10 * BLOCK_BYTES]);
    }
}

// The last sector of a file must not cost a request of its own.
void testEndOfFile()
{
    constexpr uint32_t COMMAND_BYTES = 64 * 1024;
    const auto disk = std::make_shared<RamDisk>(Bytes(DISK_BYTES));
    BlockCache cache(disk, BLOCK_COUNT);
    for (const uint32_t size :
         {BLOCK_BYTES + 1, 20000u, COMMAND_BYTES - 1, COMMAND_BYTES, COMMAND_BYTES + 1, 200000u}) {
        Bytes data(size);
        const uint64_t requestsBefore = disk->requestCount();
        CHECK_OK(cache.read(DISK_BYTES - 210 * 1024, size, data.data()));
        CHECK(disk->requestCount() - requestsBefore <= (size > COMMAND_BYTES ? 2 : 1));
    }
}

// The cache then does without more blocks, but keeps what it has.
void testUsedUpMemory()
{
    BlockCache cache(std::make_shared<RamDisk>(Bytes(DISK_BYTES)), BLOCK_COUNT);
    uint8_t byte = 1;
    CHECK_OK(cache.write(0, 1, &byte));

    isMemoryUsedUp = true;
    CHECK_STATUS(Status::OutOfMemory, cache.read(BLOCK_BYTES, 1, &byte));
    CHECK_OK(cache.read(0, 1, &byte));
    CHECK(byte == 1);

    isMemoryUsedUp = false;
    CHECK_OK(cache.read(BLOCK_BYTES, 1, &byte));
}

void testEndOfDisk()
{
    const auto disk = std::make_shared<RamDisk>(Bytes(DISK_BYTES));
    BlockCache cache(disk, BLOCK_COUNT);
    uint8_t byte;

    CHECK_OK(cache.read(DISK_BYTES - 1, 1, &byte));
    CHECK_STATUS(Status::Corrupt, cache.read(DISK_BYTES, 1, &byte));
    CHECK_STATUS(Status::Corrupt, cache.write(DISK_BYTES - 1, 2, "ab"));
    CHECK_STATUS(Status::Corrupt, cache.read(UINT64_MAX, 1, &byte));
}

} // namespace

int main()
{
    for (unsigned seed = 1; seed <= 5; ++seed)
        RandomRequests(seed).make(10000);

    testOrderOfChanges();
    testDefect();
    testReadingCluster();
    testDefectOfCachedDevice();
    testCachedDevice();
    testFailingFlush();
    testEndOfFile();
    testUsedUpMemory();
    testEndOfDisk();

    std::printf("ok\n");
}
