// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/disk_format.h"

#include "core/fat_volume.h"
#include "core/mount.h"
#include "core/partition_table.h"

#include <algorithm>
#include <cstring>
#include <functional>

namespace {

constexpr uint32_t KB = 1024;
constexpr uint32_t MB = 1024 * KB;
constexpr uint64_t GB = 1024 * MB;

constexpr uint32_t CHUNK_BYTES = 64 * KB;

// ---- Layout -----------------------------------------------------------------

// The partition starts and ends at whole megabytes, which suits flash memory. At least
// one stays free on both sides, which is more than any partition table needs.
Partition planPartition(uint64_t sectorCount, uint32_t sectorSize)
{
    const uint32_t sectorsPerMegabyte = MB / sectorSize;
    const uint64_t megabytes = sectorCount / sectorsPerMegabyte;
    return {sectorsPerMegabyte, megabytes > 2 ? (megabytes - 2) * sectorsPerMegabyte : 0};
}

uint32_t chooseClusterSize(DiskFormat format, uint64_t partitionBytes, uint32_t sectorSize)
{
    if (format == DiskFormat::ExFat) { // like Windows
        const uint32_t bytes = partitionBytes < 256 * MB ? 4 * KB : partitionBytes < 32 * GB ? 32 * KB : 128 * KB;
        return std::max(bytes, sectorSize);
    }

    // As large as every device can handle, because the tables are small then. The Xbox needs a second for each
    // megabyte of them. But FAT32 has to have at least 65525 clusters.
    constexpr uint32_t PLENTY_OF_CLUSTERS = 2 * 65536;
    uint32_t bytes = 32 * KB;
    while (bytes > sectorSize && partitionBytes / bytes < PLENTY_OF_CLUSTERS)
        bytes /= 2;

    return bytes;
}

// ---- Three passes -----------------------------------------------------------

// Stands in for the disk while it is formatted. What writes to it is run three times: first the
// writes are only counted, then they are made, and at last they are compared with what is on the disk.
class PassDevice final : public BlockDevice {
public:
    enum class Pass : uint8_t { Count, Write, Compare };

    PassDevice(std::shared_ptr<BlockDevice> disk, ProgressListener& listener)
        : disk_(std::move(disk)), listener_(listener)
    {}

    void begin(Pass pass, Progress::Activity activity)
    {
        pass_ = pass;
        progress_.activity = activity;
    }

    // Whether the disk may have been changed.
    bool hasWritten() const { return hasWritten_; }

    uint32_t sectorSize() const override { return disk_->sectorSize(); }
    uint64_t sectorCount() const override { return disk_->sectorCount(); }
    bool isWritable() const override { return true; }

    Status read(uint64_t, uint32_t, void*) override { return Status::Unsupported; } // would differ from pass to pass

    Status write(uint64_t sector, uint32_t count, const void* buffer) override
    {
        const uint32_t bytes = count * sectorSize();
        if (pass_ == Pass::Count) {
            progress_.bytesTotal += 2 * bytes; // for the two other passes
            return Status::Ok;
        }

        if (listener_.isCancelRequested())
            return Status::Canceled;

        hasWritten_ = true;
        const Status status = pass_ == Pass::Write ? disk_->write(sector, count, buffer)
                                                   : compare(sector, count, buffer);

        progress_.bytesDone += bytes;
        progress_.bytesCopied += bytes;
        listener_.onProgress(progress_);
        return status;
    }

    Status flush() override { return pass_ == Pass::Write ? disk_->flush() : Status::Ok; }

private:
    Status compare(uint64_t sector, uint32_t count, const void* expected)
    {
        found_.resize(size_t(count) * sectorSize());
        if (const Status status = disk_->read(sector, count, found_.data()); status != Status::Ok)
            return status;

        return std::memcmp(found_.data(), expected, found_.size()) == 0 ? Status::Ok : Status::Unreliable;
    }

    std::shared_ptr<BlockDevice> disk_;
    ProgressListener& listener_;
    Pass pass_ = Pass::Count;
    bool hasWritten_ = false;
    Progress progress_;
    std::vector<uint8_t> found_;
};

// ---- Preparing the disk -----------------------------------------------------

// Shows that the disk accepts writes, before anything is erased. If the sector cannot
// be read, there is nothing in it to keep, and writing may even repair it.
Status rewriteLastSector(BlockDevice& disk)
{
    std::vector<uint8_t> sector(disk.sectorSize());
    const uint64_t last = disk.sectorCount() - 1;
    if (disk.read(last, 1, sector.data()) == Status::DeviceRemoved)
        return Status::DeviceRemoved;

    return disk.write(last, 1, sector.data());
}

Status writeZeros(BlockDevice& disk, uint64_t firstSector, uint64_t sectorCount)
{
    const std::vector<uint8_t> zeros(CHUNK_BYTES);
    const uint32_t sectorsPerChunk = CHUNK_BYTES / disk.sectorSize();
    while (sectorCount > 0) {
        const uint32_t count = uint32_t(std::min<uint64_t>(sectorCount, sectorsPerChunk));
        if (const Status status = disk.write(firstSector, count, zeros.data()); status != Status::Ok)
            return status;

        firstSector += count;
        sectorCount -= count;
    }

    return Status::Ok;
}

// Clears the few places by which computers and the Xbox find the partitions of a disk, or a file system
// that spans all of it. Without them, a half-erased disk is not mistaken for a complete one.
Status eraseSignatures(BlockDevice& disk)
{
    if (const Status status = writeEmptyPartitionTable(disk); status != Status::Ok)
        return status; // as long as the old table is there, nothing else may be missing

    // The Xbox looks here if there is no table. What it finds may be decades old and unrelated to the current table.
    std::vector<Partition> places = standardXboxPartitions(disk);
    for (Partition& place : places)
        place.sectorCount = 1;

    // A file system without a table. Those of Linux and of discs begin somewhat later, Btrfs at 64 KB.
    const uint32_t chunkSectors = CHUNK_BYTES / disk.sectorSize();
    places.push_back({1, chunkSectors - 1});
    places.push_back({chunkSectors, chunkSectors});
    places.push_back({disk.sectorCount() - 1, 1}); // the second copy of a GPT

    // If there is a defect in one place, the others are all the more important.
    constexpr int MAX_ERRORS = 3; // then the disk does not respond anymore
    int errorCount = 0;
    Status result = Status::Ok;
    for (size_t i = 0; i < places.size() && errorCount < MAX_ERRORS; ++i) {
        const Status status = writeZeros(disk, places[i].firstSector, places[i].sectorCount);
        errorCount += status != Status::Ok;
        result = firstError(result, status);
    }

    return firstError(result, disk.flush());
}

// Forged drives have less space than they say, and so have large ones behind an adapter that is too old for them.
// What is written beyond that is lost or ends up nearer to the start: usually a power of two away, because
// superfluous address bits are ignored. So these places get contents that tell them apart.
Status writeMarks(BlockDevice& disk, const Partition& partition, uint64_t uniqueNumber)
{
    const uint32_t chunkSectors = CHUNK_BYTES / disk.sectorSize();
    const uint64_t lastDistance = partition.sectorCount - chunkSectors;
    std::vector<uint64_t> distances = {0};
    for (uint64_t distance = MB / disk.sectorSize(); distance + chunkSectors <= lastDistance; distance *= 2)
        distances.push_back(distance);

    distances.push_back(lastDistance);

    // From the end to the start. When the far places are read back, what is nearer
    // has already replaced them, or pushed them out of the drive's cache.
    for (auto distance = distances.rbegin(); distance != distances.rend(); ++distance) {
        const std::vector<uint64_t> mark(CHUNK_BYTES / sizeof(uint64_t), uniqueNumber + *distance);
        if (const Status status = disk.write(partition.firstSector + *distance, chunkSectors, mark.data());
            status != Status::Ok)
            return status;
    }

    return Status::Ok;
}

// Removes the parts of old file systems that the new one does not overwrite, but by which computers
// would recognize them.
Status eraseTraces(BlockDevice& disk, const std::vector<Partition>& oldPartitions, const Partition& newPartition)
{
    Status status = writeZeros(disk, 0, newPartition.firstSector + MB / disk.sectorSize());
    for (size_t i = 0; i < oldPartitions.size() && status == Status::Ok; ++i)
        status = writeZeros(disk, oldPartitions[i].firstSector, 1);

    const uint64_t end = newPartition.firstSector + newPartition.sectorCount;
    return status == Status::Ok ? writeZeros(disk, end, disk.sectorCount() - end) : status;
}

// ---- The finished disk ------------------------------------------------------

Status openPartition(const std::shared_ptr<BlockDevice>& disk, const Partition& partition,
                     std::unique_ptr<Volume>& volume)
{
    FileSystemType type;
    return mountPartition(disk, partition, PartitionScheme::Mbr, type, volume);
}

Status writeLabel(const std::shared_ptr<BlockDevice>& disk, const Partition& partition, const std::string& label)
{
    std::unique_ptr<Volume> volume;
    if (const Status status = openPartition(disk, partition, volume); status != Status::Ok)
        return status;

    const Status status = static_cast<FatVolume&>(*volume).setLabel(label);
    return firstError(status, volume->settle());
}

// Looks at the disk in the same way as when it is plugged in.
Status checkFinishedDisk(const std::shared_ptr<BlockDevice>& disk, const Partition& partition,
                         const FormatSettings& settings)
{
    std::vector<Partition> partitions;
    PartitionScheme scheme;
    if (const Status status = findPartitions(*disk, partitions, scheme); status != Status::Ok)
        return status;

    if (partitions.size() != 1 || partitions[0].firstSector != partition.firstSector
        || partitions[0].sectorCount != partition.sectorCount)
        return Status::Unreliable;

    std::unique_ptr<Volume> volume;
    std::vector<Entry> entries;
    SpaceInfo space;

    Status status = openPartition(disk, partitions[0], volume);
    if (status == Status::Ok)
        status = volume->list("/", entries);

    if (status == Status::Ok)
        status = volume->querySpace(space);

    if (status != Status::Ok)
        return status;

    const bool isRight = std::strcmp(volume->fileSystemName(), nameOf(settings.format)) == 0
                      && volume->label() == settings.label && entries.empty() && space.freeBytes > 0;
    return isRight ? Status::Ok : Status::Unreliable;
}

} // namespace

const char* nameOf(DiskFormat format)
{
    return format == DiskFormat::Fat32 ? "FAT32" : "exFAT";
}

const NameRules& labelRulesOf(DiskFormat format)
{
    return format == DiskFormat::Fat32 ? FAT_LABEL_RULES : EXFAT_LABEL_RULES;
}

bool canHaveFormat(uint64_t sectorCount, uint32_t sectorSize, DiskFormat format)
{
    // Not only 65525 clusters and the tables, but also the distance from that number
    // that Microsoft asks for, because other programs miscount by a few.
    constexpr uint64_t MIN_FAT32_SECTORS = 70000;
    constexpr uint64_t FAT32_LIMIT_BYTES = 2048 * GB;
    constexpr uint64_t MIN_EXFAT_SECTORS = 8192;

    const Partition partition = planPartition(sectorCount, sectorSize);
    if (format == DiskFormat::ExFat)
        return partition.sectorCount >= MIN_EXFAT_SECTORS;

    return partition.sectorCount >= MIN_FAT32_SECTORS && sectorCount * sectorSize < FAT32_LIMIT_BYTES;
}

Status formatDisk(std::shared_ptr<BlockDevice> disk, const FormatSettings& settings, ProgressListener& listener)
{
    using Pass = PassDevice::Pass;
    using Activity = Progress::Activity;

    if (!disk->isWritable())
        return Status::ReadOnly;
    if (!canHaveFormat(disk->sectorCount(), disk->sectorSize(), settings.format))
        return Status::Unsupported;
    if (!isLegalName(settings.label, labelRulesOf(settings.format)))
        return Status::InvalidName;

    std::vector<Partition> oldPartitions;
    PartitionScheme oldScheme;
    const Status searched = findPartitions(*disk, oldPartitions, oldScheme);
    if (searched == Status::DeviceRemoved)
        return searched; // after any other error, writing may bring the disk back to life

    const Partition partition = planPartition(disk->sectorCount(), disk->sectorSize());
    const bool isExFat = settings.format == DiskFormat::ExFat;
    const FatVolume::FormatOptions options = {
        isExFat, chooseClusterSize(settings.format, partition.sectorCount * disk->sectorSize(), disk->sectorSize()),
        uint32_t(partition.firstSector), settings.label, currentDateTime()};

    const PackedDateTime time = packDateTime(options.now, FAT_FIRST_YEAR);
    const uint64_t uniqueNumber = disk->sectorCount() << 32 ^ (uint32_t(time.date) << 16 | time.time);

    const auto device = std::make_shared<PassDevice>(disk, listener);
    PartitionDevice target(device, partition.firstSector, partition.sectorCount);

    struct Step {
        Activity activity;
        std::function<Status()> write; // always writes the same
    };

    const Step preparation[] = {
        {Activity::Erasing, [&] { return eraseSignatures(*device); }},
        {Activity::Erasing, [&] { return writeMarks(*device, partition, uniqueNumber); }},
        {Activity::Erasing, [&] { return eraseTraces(*device, oldPartitions, partition); }},
        {Activity::Formatting, [&] { return FatVolume::format(target, options); }},
    };

    const FileSystemType type = isExFat ? FileSystemType::ExFat : FileSystemType::Fat;
    const Step table = {Activity::Formatting,
                        [&] { return writePartitionTable(*device, partition, type, uniqueNumber); }};

    const auto writeAndCompare = [&device](const Step& step) {
        device->begin(Pass::Write, step.activity);
        Status status = step.write();
        if (status == Status::Ok)
            status = device->flush();

        if (status != Status::Ok)
            return status;

        device->begin(Pass::Compare, Activity::Verifying);
        return step.write();
    };

    // Counting also shows that formatting is possible, before anything is erased.
    device->begin(Pass::Count, Activity::Erasing);
    Status status = table.write();
    for (const Step& step : preparation)
        status = firstError(status, step.write());

    if (status == Status::Ok)
        status = rewriteLastSector(*disk);

    if (status != Status::Ok)
        return status;

    for (const Step& step : preparation) {
        if (status == Status::Ok)
            status = writeAndCompare(step);
    }

    if (status == Status::Ok)
        status = writeLabel(disk, partition, settings.label);

    if (status == Status::Ok)
        status = writeAndCompare(table);

    if (status == Status::Ok)
        status = checkFinishedDisk(disk, partition, settings);

    if (status != Status::Ok && device->hasWritten())
        (void)eraseSignatures(*disk); // it must not look as if it was in order

    return status;
}
