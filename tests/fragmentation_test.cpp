// SPDX-License-Identifier: GPL-3.0-or-later
//
// Finds out in how many pieces files end up on a drive. On an empty one, each file has to be in one piece. Later, some
// file systems fill the gaps that deleted files have left. Then a file may only go on elsewhere if something is in its
// way.
//
// usage: fragmentation_test <image>

#include "check.h"
#include "image_device.h"
#include "volume_support.h"

#include <cstring>
#include <map>

namespace {

constexpr uint32_t BLOCK_BYTES = 512; // no cluster is smaller

// What each block of a file begins with. That makes it possible to find the files on the drive without knowing
// anything about its file system. A number must not be used twice, because deleted files leave their contents behind.
struct Stamp {
    uint64_t magic = 0;
    uint32_t file = 0;
    uint32_t block = 0;

    static constexpr uint64_t MAGIC = 0x3E6C8D21A59B47F0;

    bool isValid() const { return magic == MAGIC; }

    bool isBehind(const Stamp& other) const
    {
        return isValid() && other.isValid() && file == other.file && block == other.block + 1;
    }
};

class TestedDrive {
public:
    explicit TestedDrive(const std::string& image)
        : device_(std::make_shared<ImageDevice>(image)), volume_(mountImage(device_))
    {}

    void plugInAgain()
    {
        CHECK_OK(volume_->settle());
        volume_ = nullptr;
        volume_ = mountImage(device_);
    }

    void writeFile(uint32_t file, uint32_t blockCount)
    {
        std::vector<uint8_t> contents(size_t(blockCount) * BLOCK_BYTES);
        for (uint32_t block = 0; block < blockCount; ++block) {
            const Stamp stamp = {Stamp::MAGIC, file, block};
            std::memcpy(&contents[size_t(block) * BLOCK_BYTES], &stamp, sizeof stamp);
        }

        std::unique_ptr<FileWriter> writer;
        CHECK_OK(volume_->createFile(pathOf(file), contents.size(), writer));
        constexpr size_t BUFFER_BYTES = 256 * 1024; // as when files are copied
        for (size_t position = 0; position < contents.size(); position += BUFFER_BYTES)
            CHECK_OK(writer->write(&contents[position], uint32_t(std::min(BUFFER_BYTES, contents.size() - position))));

        CHECK_OK(writer->commit({2004, 6, 15, 12, 0, 0}, {}));
        blockCounts_[file] = blockCount;
    }

    void remove(uint32_t file)
    {
        CHECK_OK(volume_->remove(pathOf(file)));
        blockCounts_.erase(file);
    }

    // Reads the whole drive. Returns the number of pieces for each file.
    std::map<uint32_t, int> findPieces()
    {
        CHECK_OK(volume_->settle());
        std::map<uint32_t, int> pieces;
        Stamp previous;

        std::vector<uint8_t> buffer(1024 * 1024);
        const uint64_t sectorsAtOnce = buffer.size() / device_->sectorSize();
        for (uint64_t sector = 0; sector < device_->sectorCount(); sector += sectorsAtOnce) {
            const uint32_t count = uint32_t(std::min(sectorsAtOnce, device_->sectorCount() - sector));
            CHECK_OK(device_->read(sector, count, buffer.data()));
            for (size_t position = 0; position < size_t(count) * device_->sectorSize(); position += BLOCK_BYTES) {
                Stamp stamp;
                std::memcpy(&stamp, &buffer[position], sizeof stamp);
                if (!stamp.isBehind(previous)) {
                    if (exists(stamp))
                        ++pieces[stamp.file];

                    const bool isFree = stamp.magic == 0 || (stamp.isValid() && !exists(stamp));
                    CHECK(!isFree || !goesOnElsewhere(previous));
                }

                previous = stamp;
            }
        }

        return pieces;
    }

private:
    static std::string pathOf(uint32_t file) { return "/file " + std::to_string(file); }

    bool exists(const Stamp& stamp) const { return stamp.isValid() && blockCounts_.count(stamp.file); }

    bool goesOnElsewhere(const Stamp& stamp) const
    {
        return exists(stamp) && stamp.block + 1 < blockCounts_.at(stamp.file);
    }

    std::shared_ptr<ImageDevice> device_;
    std::unique_ptr<Volume> volume_;
    std::map<uint32_t, uint32_t> blockCounts_; // of the files on the drive, by their numbers
};

// The highest number of pieces of the files from `first` on.
int mostPieces(const char* situation, const std::map<uint32_t, int>& pieces, uint32_t first)
{
    int fileCount = 0, wholeCount = 0, most = 0;
    for (auto i = pieces.lower_bound(first); i != pieces.end(); ++i) {
        ++fileCount;
        wholeCount += i->second == 1;
        most = std::max(most, i->second);
    }

    std::printf("%s: %d of %d files in one piece, the others in up to %d\n", situation, wholeCount, fileCount, most);
    return most;
}

} // namespace

int main(int argumentCount, char** arguments)
{
    CHECK(argumentCount == 2);
    TestedDrive drive(arguments[1]);

    constexpr uint32_t FILE_COUNT = 100;
    uint32_t nextFile = 0;
    const auto writeFiles = [&](uint32_t count) {
        for (; count > 0; --count, ++nextFile)
            drive.writeFile(nextFile, 10 + nextFile * 7919 % 1000); // 5 to 500 KB
    };

    writeFiles(FILE_COUNT);
    CHECK(mostPieces("empty drive", drive.findPieces(), 0) == 1);

    for (uint32_t file = 0; file < FILE_COUNT; file += 3)
        drive.remove(file);

    writeFiles(20);
    (void)mostPieces("with gaps", drive.findPieces(), FILE_COUNT);

    for (uint32_t file = 1; file < FILE_COUNT; file += 3)
        drive.remove(file);

    drive.plugInAgain();
    const uint32_t firstNewFile = nextFile;
    writeFiles(20);
    drive.writeFile(nextFile, 20000);
    (void)mostPieces("with gaps, plugged in again", drive.findPieces(), firstNewFile);
}
