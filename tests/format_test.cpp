// SPDX-License-Identifier: GPL-3.0-or-later
//
// Formats disk images as the app does.
//
// usage: format_test <image> <FAT32 or exFAT> <name of the drive> [sector size]
//        format_test --cancel <image> <FAT32 or exFAT> <n>   cancels when asked for the first time after n questions
//        format_test --limits     compares what canHaveFormat() says with what is possible
//        format_test --failures <image> <FAT32 or exFAT>
//                                 lets each request fail, and cancels at every moment. The image
//                                 has a file "kept.txt", which has to stay readable or to be gone for good.
//        format_test --names      suggests names for drives and formats with them
//        format_test --forged     disks that are smaller than they claim
//        format_test --old-xbox   a disk that was in an Xbox long ago. Nothing of that may come back.

#include "check.h"
#include "core/disk_format.h"
#include "core/fat_volume.h"
#include "core/mount.h"
#include "image_device.h"
#include "ram_disk.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <unordered_map>

namespace {

class QuietListener : public ProgressListener {
public:
    void onProgress(const Progress& progress) override
    {
        CHECK(progress.bytesDone >= last_.bytesDone);
        CHECK(progress.bytesDone <= progress.bytesTotal);
        last_ = progress;
    }

    bool isCancelRequested() override { return questionsLeft_-- <= 0; }

    void cancelAfter(int64_t questions) { questionsLeft_ = questions; }
    bool isComplete() const { return last_.bytesTotal > 0 && last_.bytesDone == last_.bytesTotal; }

private:
    int64_t questionsLeft_ = INT64_MAX;
    Progress last_;
};

DiskFormat formatNamed(const std::string& name)
{
    CHECK(name == "FAT32" || name == "exFAT");
    return name == "FAT32" ? DiskFormat::Fat32 : DiskFormat::ExFat;
}

void formatImage(const std::string& image, const FormatSettings& settings, uint32_t sectorSize)
{
    const auto disk = std::make_shared<ImageDevice>(image, sectorSize);
    QuietListener listener;
    CHECK(canHaveFormat(disk->sectorCount(), sectorSize, settings.format));
    CHECK_OK(formatDisk(disk, settings, listener));
    CHECK(listener.isComplete());

    std::vector<Partition> partitions;
    PartitionScheme scheme;
    CHECK_OK(findPartitions(*disk, partitions, scheme));
    CHECK(partitions.size() == 1);
    std::printf("%s %llu %llu\n", nameOf(scheme), (unsigned long long)partitions[0].firstSector * sectorSize,
                (unsigned long long)partitions[0].sectorCount * sectorSize);
}

void cancelFormatting(const std::string& image, DiskFormat format, int64_t questionsBefore)
{
    QuietListener listener;
    listener.cancelAfter(questionsBefore);
    CHECK_STATUS(Status::Canceled, formatDisk(std::make_shared<ImageDevice>(image), {format, "NEW"}, listener));
}

// ---- Limits -----------------------------------------------------------------

// Has the size of a real disk but keeps nothing.
class HugeDisk final : public BlockDevice {
public:
    HugeDisk(uint64_t sectorCount, uint32_t sectorSize) : sectorCount_(sectorCount), sectorSize_(sectorSize) {}

    uint32_t sectorSize() const override { return sectorSize_; }
    uint64_t sectorCount() const override { return sectorCount_; }
    bool isWritable() const override { return true; }

    Status read(uint64_t sector, uint32_t count, void* buffer) override
    {
        CHECK(sector < sectorCount_ && count <= sectorCount_ - sector);
        std::memset(buffer, 0, size_t(count) * sectorSize_);
        return Status::Ok;
    }

    Status write(uint64_t, uint32_t, const void*) override { return Status::IoError; }
    Status flush() override { return Status::Ok; }

private:
    uint64_t sectorCount_;
    uint32_t sectorSize_;
};

// Whatever canHaveFormat() allows gets as far as the first write. That comes after the library has agreed.
void testLimits()
{
    constexpr uint64_t MB = 1024 * 1024;
    for (const uint32_t sectorSize : {512u, 1024u, 2048u, 4096u}) {
        std::set<uint64_t> sectorCounts;
        for (uint64_t megabytes = 1; megabytes < 600; ++megabytes)
            sectorCounts.insert(megabytes * MB / sectorSize);

        for (uint64_t bytes = 512 * MB; bytes <= 16384 * 1024 * MB; bytes *= 2) {
            for (const int64_t difference :
                 {-3 * int64_t(MB), -int64_t(MB), -int64_t(sectorSize), int64_t(0), int64_t(MB), 3 * int64_t(MB)})
                sectorCounts.insert(uint64_t(int64_t(bytes) + difference) / sectorSize);
        }

        sectorCounts.insert(UINT32_MAX);
        for (const DiskFormat format : {DiskFormat::Fat32, DiskFormat::ExFat}) {
            uint64_t smallest = 0;
            uint64_t largest = 0;
            for (const uint64_t sectorCount : sectorCounts) {
                QuietListener listener;
                const auto disk = std::make_shared<HugeDisk>(sectorCount, sectorSize);
                const bool isPossible = canHaveFormat(sectorCount, sectorSize, format);
                CHECK_STATUS(isPossible ? Status::IoError : Status::Unsupported,
                             formatDisk(disk, {format, "TEST"}, listener));

                if (isPossible && smallest == 0)
                    smallest = sectorCount;

                if (isPossible)
                    largest = sectorCount;
            }

            std::printf("%s with sectors of %u bytes: %llu MB to %llu GB\n", nameOf(format), sectorSize,
                        (unsigned long long)(smallest * sectorSize / MB),
                        (unsigned long long)(largest * sectorSize / MB / 1024));
        }
    }
}

// ---- Names ------------------------------------------------------------------

// The name that a drive has had is suggested as the new one, if necessary after some changes.
void testNames()
{
    struct Suggestion {
        const char* oldName;
        const char* forFat32;
        const char* forExFat;
    };

    const Suggestion suggestions[] = {
        {"M_FAT32", "M_FAT32", "M_FAT32"},
        {"Mein St\u00FCck", "MEIN ST_CK", "Mein St\u00FCck"},
        {"\u041C\u043E\u0439 \u0414\u0438\u0441\u043A", "___ ____", "\u041C\u043E\u0439 \u0414\u0438\u0441\u043A"},
        {" a.b ", " A_B", " a.b"},
        {"GAMES \U0001F600", "GAMES _", "GAMES \U0001F600"},
        {"0123456789\U0001F600", nullptr, nullptr}, // one too many for exFAT, as the last character counts twice
        {"WD Elements 2.5", nullptr, nullptr}, // no file with an extension
        {"Films and series, from 2024 onwards", nullptr, nullptr},
        {"no name", "NO NAME", "no name"},
        {" ", nullptr, nullptr},
        {"...", nullptr, nullptr},
    };
    for (const Suggestion& suggestion : suggestions) {
        for (const DiskFormat format : {DiskFormat::Fat32, DiskFormat::ExFat}) {
            const NameRules& rules = labelRulesOf(format);
            const std::string label = makeLegalName(suggestion.oldName, rules);
            const char* const expected = format == DiskFormat::Fat32 ? suggestion.forFat32 : suggestion.forExFat;
            std::printf("%s: \"%s\" becomes \"%s\"\n", nameOf(format), suggestion.oldName, label.c_str());

            CHECK(isLegalName(label, rules) && !label.empty());
            CHECK(!expected || label == expected);

            QuietListener listener;
            CHECK_OK(
                formatDisk(std::make_shared<RamDisk>(RamDisk::Bytes(40 * 1024 * 1024)), {format, label}, listener));
        }
    }
}

// ---- Failures ---------------------------------------------------------------

const char KEPT_FILE[] = "/kept.txt";
const FormatSettings SETTINGS[] = {{DiskFormat::Fat32, "NEW NAME"}, {DiskFormat::ExFat, "New name"}};

enum class Outcome { Untouched, Unusable, Formatted };

bool isKept(Volume& volume)
{
    std::unique_ptr<FileReader> reader;
    if (volume.openFile(KEPT_FILE, reader) != Status::Ok)
        return false;

    std::string contents(size_t(reader->size()), '\0');
    uint32_t bytesRead = 0;
    CHECK_OK(reader->read(contents.data(), uint32_t(contents.size()), bytesRead));
    CHECK(bytesRead == contents.size() && contents.size() > 100000
          && contents.find_first_not_of('k') == std::string::npos);
    return true;
}

// What the next one to plug the disk in finds on it. Nothing but these three is acceptable.
Outcome lookAt(const RamDisk& disk, const FormatSettings& settings)
{
    const auto copy = std::make_shared<RamDisk>(disk.contents());
    std::vector<Partition> partitions;
    PartitionScheme scheme;
    CHECK_OK(findPartitions(*copy, partitions, scheme));

    Outcome outcome = Outcome::Unusable;
    for (const Partition& partition : partitions) {
        FileSystemType type;
        std::unique_ptr<Volume> volume;
        if (mountPartition(copy, partition, scheme, type, volume) != Status::Ok)
            continue;

        if (isKept(*volume)) {
            outcome = Outcome::Untouched;
            continue;
        }

        std::vector<Entry> entries;
        CHECK_OK(volume->list("/", entries));
        CHECK(entries.empty() && partitions.size() == 1);
        CHECK(volume->label() == settings.label);
        CHECK(std::strcmp(volume->fileSystemName(), nameOf(settings.format)) == 0);
        outcome = Outcome::Formatted;
    }

    return outcome;
}

void testFailures(const std::string& image, const FormatSettings& settings)
{
    const std::shared_ptr<RamDisk> disk = loadImage(image);
    CHECK(lookAt(*disk, settings) == Outcome::Untouched);

    QuietListener listener;
    const uint64_t requestsBefore = disk->requestCount();
    CHECK_OK(formatDisk(disk, settings, listener));
    const uint64_t requestCount = disk->requestCount() - requestsBefore;
    CHECK(lookAt(*disk, settings) == Outcome::Formatted);

    int outcomes[3] = {};
    for (const Status error : {Status::IoError, Status::DeviceRemoved, Status::ReadOnly}) {
        for (uint64_t request = 0; request < requestCount; ++request) {
            disk->startOver();
            disk->failAt(request, error);
            QuietListener quietListener;
            const Status status = formatDisk(disk, settings, quietListener);

            const Outcome outcome = lookAt(*disk, settings);
            ++outcomes[int(outcome)];

            if (status == Status::Ok)
                CHECK(outcome == Outcome::Formatted);
            else
                CHECK(outcome != Outcome::Formatted
                      || error == Status::DeviceRemoved); // pulled out during the last check
        }
    }

    std::printf("%llu requests failed: %d times nothing had changed, %d times unusable, %d times complete\n",
                (unsigned long long)requestCount * 3, outcomes[0], outcomes[1], outcomes[2]);

    int cancelCount = 0;
    for (Status status = Status::Canceled; status != Status::Ok; ++cancelCount) {
        disk->startOver();
        QuietListener impatientListener;
        impatientListener.cancelAfter(cancelCount);
        status = formatDisk(disk, settings, impatientListener);

        CHECK(status == Status::Ok || status == Status::Canceled);
        const Outcome expected = status == Status::Ok ? Outcome::Formatted
                               : cancelCount == 0     ? Outcome::Untouched
                                                      : Outcome::Unusable;
        CHECK(lookAt(*disk, settings) == expected);
    }

    std::printf("canceled at %d moments\n", cancelCount - 1);

    // Names that are not allowed, before anything is changed.
    disk->startOver();
    for (const char* label : {"", "TWELVE CHARS", "A:B", "A.", "\xC3\x28"})
        CHECK_STATUS(Status::InvalidName, formatDisk(disk, {settings.format, label}, listener));

    CHECK(disk->writes().empty());
}

// ---- Large disks with little on them ----------------------------------------

constexpr uint64_t SECTORS_PER_GB = 1024 * 1024 * 2;

// Only the sectors that are not empty take memory. Can claim to be larger than it is.
class SparseDisk final : public BlockDevice {
public:
    enum class Excess { Lost, StartsOver }; // what happens to data beyond the real end

    explicit SparseDisk(uint64_t sectorCount) : SparseDisk(sectorCount, sectorCount, Excess::Lost) {}

    SparseDisk(uint64_t sectorCount, uint64_t realSectorCount, Excess excess)
        : sectorCount_(sectorCount), realSectorCount_(realSectorCount), excess_(excess)
    {}

    uint32_t sectorSize() const override { return SECTOR_BYTES; }
    uint64_t sectorCount() const override { return sectorCount_; }
    bool isWritable() const override { return true; }

    Status read(uint64_t sector, uint32_t count, void* buffer) override
    {
        CHECK(sector < sectorCount_ && count <= sectorCount_ - sector);
        auto* bytes = static_cast<uint8_t*>(buffer);
        for (uint32_t i = 0; i < count; ++i, bytes += SECTOR_BYTES) {
            const auto found = sectors_.find(realPlace(sector + i));
            if (found == sectors_.end())
                std::memset(bytes, 0, SECTOR_BYTES);
            else
                std::memcpy(bytes, found->second.data(), SECTOR_BYTES);
        }

        return Status::Ok;
    }

    Status write(uint64_t sector, uint32_t count, const void* buffer) override
    {
        CHECK(sector < sectorCount_ && count <= sectorCount_ - sector);
        const auto* bytes = static_cast<const uint8_t*>(buffer);
        for (uint32_t i = 0; i < count; ++i, bytes += SECTOR_BYTES) {
            const uint64_t place = realPlace(sector + i);
            if (place == defectivePlace_)
                return Status::IoError;

            if (place >= realSectorCount_)
                continue;

            const std::vector<uint8_t> data(bytes, bytes + SECTOR_BYTES);
            if (std::all_of(data.begin(), data.end(), [](uint8_t byte) { return byte == 0; }))
                sectors_.erase(place);
            else
                sectors_[place] = data;
        }

        return Status::Ok;
    }

    Status flush() override { return Status::Ok; }

    // This sector cannot be written anymore. What is in front of it in the same request can.
    void setDefect(uint64_t sector) { defectivePlace_ = sector; }

private:
    static constexpr uint32_t SECTOR_BYTES = 512;

    uint64_t realPlace(uint64_t sector) const
    {
        return excess_ == Excess::StartsOver ? sector % realSectorCount_ : sector;
    }

    uint64_t sectorCount_;
    uint64_t realSectorCount_;
    Excess excess_;
    uint64_t defectivePlace_ = UINT64_MAX;
    std::unordered_map<uint64_t, std::vector<uint8_t>> sectors_;
};

// "FAT32 MBR", or "" if there is no drive that can be opened.
std::string lookAtDrives(const std::shared_ptr<BlockDevice>& disk)
{
    std::vector<Partition> partitions;
    PartitionScheme scheme;
    CHECK_OK(findPartitions(*disk, partitions, scheme));

    std::string found;
    for (const Partition& partition : partitions) {
        FileSystemType type;
        std::unique_ptr<Volume> volume;
        if (mountPartition(disk, partition, scheme, type, volume) == Status::Ok)
            found += std::string(found.empty() ? "" : ", ") + volume->fileSystemName() + " " + nameOf(scheme);
    }

    return found;
}

void testForgedDisks()
{
    struct Forgery {
        uint64_t claimedSectors;
        uint64_t realSectors;
    };

    const Forgery forgeries[] = {
        {1024 * SECTORS_PER_GB, 8 * SECTORS_PER_GB},
        {16 * SECTORS_PER_GB, 8 * SECTORS_PER_GB},
        {128 * SECTORS_PER_GB - 12345, 4 * SECTORS_PER_GB},
        {10 * SECTORS_PER_GB, 8 * SECTORS_PER_GB},
        {4096 * SECTORS_PER_GB, 2048 * SECTORS_PER_GB}, // behind an adapter with 32 bits for the number of a sector
        {SECTORS_PER_GB, 8192},
        {SECTORS_PER_GB, 1},
    };

    int count = 0;
    for (const Forgery& forgery : forgeries) {
        for (const SparseDisk::Excess excess : {SparseDisk::Excess::Lost, SparseDisk::Excess::StartsOver}) {
            for (const FormatSettings& settings : SETTINGS) {
                if (!canHaveFormat(forgery.claimedSectors, 512, settings.format))
                    continue;

                const auto disk = std::make_shared<SparseDisk>(forgery.claimedSectors, forgery.realSectors, excess);
                QuietListener listener;
                CHECK_STATUS(Status::Unreliable, formatDisk(disk, settings, listener));
                CHECK(lookAtDrives(disk).empty());
                ++count;
            }
        }
    }

    std::printf("%d forged disks recognized\n", count);
}

// The Xbox has its largest partition here, without any table.
constexpr uint64_t XBOX_DATA_PARTITION = 0x55F400;

// Was in an Xbox once, and has been used with a computer since then.
std::shared_ptr<SparseDisk> makeOldXboxDisk()
{
    constexpr uint32_t FATX_HEADER[] = {0x58544146, 12345, 32, 1};
    std::vector<uint8_t> superblock(4096);
    std::memcpy(superblock.data(), FATX_HEADER, sizeof FATX_HEADER);

    const auto disk = std::make_shared<SparseDisk>(16 * SECTORS_PER_GB);
    CHECK_OK(disk->write(XBOX_DATA_PARTITION, 8, superblock.data()));
    CHECK(lookAtDrives(disk) == "FATX Xbox");

    const Partition partition = {2048, 16 * SECTORS_PER_GB - 4096};
    PartitionDevice volume(disk, partition.firstSector, partition.sectorCount);
    CHECK_OK(FatVolume::format(volume, {false, 32768, 2048, "PC", {}}));
    CHECK_OK(writePartitionTable(*disk, partition, FileSystemType::Fat, 1));
    CHECK(lookAtDrives(disk) == "FAT32 MBR");

    return disk;
}

// Without the partition table, the old Xbox partition must not come to light.
void testOldXboxDisk()
{
    int cancelCount = 0;
    for (Status status = Status::Canceled; status != Status::Ok; ++cancelCount) {
        const auto disk = makeOldXboxDisk();
        QuietListener listener;
        listener.cancelAfter(cancelCount);
        status = formatDisk(disk, SETTINGS[0], listener);

        CHECK(status == Status::Ok || status == Status::Canceled);
        CHECK(lookAtDrives(disk) == (status == Status::Ok || cancelCount == 0 ? "FAT32 MBR" : ""));
    }

    std::printf("an old Xbox disk was canceled at %d moments\n", cancelCount - 1);

    for (const uint64_t defect : {uint64_t(0), uint64_t(1), uint64_t(127), uint64_t(200), uint64_t(1024),
                                  uint64_t(2048), XBOX_DATA_PARTITION}) {
        const auto disk = makeOldXboxDisk();
        disk->setDefect(defect);
        QuietListener listener;
        CHECK_STATUS(Status::IoError, formatDisk(disk, SETTINGS[0], listener));
        CHECK(lookAtDrives(disk) == (defect == 0 ? "FAT32 MBR" : "")); // a table that cannot be erased is left alone
    }
}

} // namespace

int main(int argumentCount, char** arguments)
{
    CHECK(argumentCount >= 2);
    const std::string command = arguments[1];
    if (command == "--limits") {
        testLimits();
        return 0;
    }

    if (command == "--names") {
        testNames();
        return 0;
    }

    if (command == "--forged") {
        testForgedDisks();
        return 0;
    }

    if (command == "--old-xbox") {
        testOldXboxDisk();
        return 0;
    }

    CHECK(argumentCount >= 4);
    if (command == "--cancel")
        cancelFormatting(arguments[2], formatNamed(arguments[3]), std::atoi(arguments[4]));
    else if (command == "--failures")
        testFailures(arguments[2], SETTINGS[int(formatNamed(arguments[3]))]);
    else
        formatImage(command, {formatNamed(arguments[2]), arguments[3]},
                    argumentCount > 4 ? uint32_t(std::atoi(arguments[4])) : 512);
}
