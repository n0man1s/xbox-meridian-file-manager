// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/fatx_volume.h"

#include "core/arithmetic.h"
#include "core/byte_access.h"
#include "core/byte_order.h"
#include "core/path.h"
#include "core/text.h"

#include <algorithm>
#include <cstring>

namespace {

// ---- Superblock -------------------------------------------------------------

constexpr uint32_t SECTORS_PER_CLUSTER_OFFSET = 8;
constexpr uint32_t ROOT_CLUSTER_OFFSET = 12;
constexpr uint32_t LABEL_OFFSET = 16;
constexpr uint32_t LABEL_LENGTH = 32; // units of UTF-16
constexpr uint32_t MAX_CLUSTER_BYTES = 1024 * 1024;

// How large the sectors are that the superblock counts, whatever those of the device are.
constexpr uint32_t HARD_DRIVE_SECTOR_BYTES = 512;
constexpr uint32_t MEMORY_UNIT_SECTOR_BYTES = 4096;
constexpr uint64_t MIN_WIDE_TABLE_ENTRIES = 0xFFF0; // a table with this many entries or more has 32 bits for each

// ---- Directories ------------------------------------------------------------

constexpr uint8_t SLOT_DELETED = 0xE5;
constexpr uint8_t SLOT_END = 0xFF; // nothing follows. Some tools write 0x00 instead.
constexpr uint8_t SLOT_END_ALTERNATIVE = 0x00;

constexpr uint32_t ENTRY_BYTES = sizeof(FatxDirectoryEntry);
constexpr uint32_t DIRECTORY_BLOCK_BYTES = 4096;
constexpr uint32_t MAX_FOLDER_BYTES = 256 * 1024;           // the console cannot open larger folders
constexpr uint32_t MAX_READABLE_FOLDER_BYTES = 4 * 1024 * 1024; // more than this means a damaged chain

constexpr uint8_t ATTRIBUTE_FOLDER = 0x10; // beside those of Attributes

bool isEnd(const FatxDirectoryEntry& entry)
{
    return entry.nameLength == SLOT_END || entry.nameLength == SLOT_END_ALTERNATIVE;
}

bool isInUse(const FatxDirectoryEntry& entry)
{
    return entry.nameLength >= 1 && entry.nameLength <= FatxDirectoryEntry::NAME_CAPACITY;
}

bool isFolder(const FatxDirectoryEntry& entry)
{
    return entry.attributes & ATTRIBUTE_FOLDER;
}

std::string nameOf(const FatxDirectoryEntry& entry)
{
    return text::fromWindows1252(entry.name, entry.nameLength);
}

void setName(FatxDirectoryEntry& entry, const std::string& name)
{
    const std::string bytes = text::toWindows1252(name);
    entry.nameLength = uint8_t(bytes.size());
    std::memset(entry.name, 0xFF, sizeof entry.name);
    std::memcpy(entry.name, bytes.data(), bytes.size());
}

void setAttributeBits(FatxDirectoryEntry& entry, const Attributes& attributes)
{
    entry.attributes = uint8_t((entry.attributes & ATTRIBUTE_FOLDER) | attributes.toBits());
}

void setModified(FatxDirectoryEntry& entry, const DateTime& modified)
{
    const PackedDateTime packed = packDateTime(modified, FATX_FIRST_YEAR);
    entry.modifiedDate = packed.date;
    entry.modifiedTime = packed.time;
}

FatxDirectoryEntry makeEntry(const std::string& name, uint8_t attributes, uint32_t firstCluster)
{
    FatxDirectoryEntry entry = {};
    setName(entry, name);
    entry.attributes = attributes;
    entry.firstCluster = firstCluster;

    const DateTime now = currentDateTime();
    const PackedDateTime packed = packDateTime(now, FATX_FIRST_YEAR);
    setModified(entry, now);
    entry.createdDate = entry.accessedDate = packed.date;
    entry.createdTime = entry.accessedTime = packed.time;
    return entry;
}

Entry describeEntry(const FatxDirectoryEntry& raw)
{
    Entry entry;
    entry.name = nameOf(raw);
    entry.isFolder = isFolder(raw);
    entry.size = entry.isFolder ? 0 : raw.size;
    entry.modified = unpackDateTime({raw.modifiedDate, raw.modifiedTime}, FATX_FIRST_YEAR);
    entry.attributes = Attributes::fromBits(raw.attributes);
    return entry;
}

std::string readLabel(const uint8_t* superblock)
{
    uint16_t units[LABEL_LENGTH];
    std::memcpy(units, superblock + LABEL_OFFSET, sizeof units);
    const auto isEnd = [](uint16_t unit) { return unit == 0 || unit == 0xFFFF; };
    return text::fromUtf16(units, size_t(std::find_if(units, units + LABEL_LENGTH, isEnd) - units));
}

} // namespace

// ---- Reading and writing files ----------------------------------------------

class FatxFileReader final : public FileReader {
public:
    FatxFileReader(FatxVolume& volume, const FatxDirectoryEntry& entry)
        : volume_(volume), cluster_(entry.firstCluster), size_(entry.size), remaining_(entry.size)
    {}

    uint64_t size() const override { return size_; }

    Status read(void* buffer, uint32_t capacity, uint32_t& bytesRead) override
    {
        const uint32_t bytesPerCluster = volume_.geometry_.bytesPerCluster;
        auto* target = static_cast<uint8_t*>(buffer);
        bytesRead = 0;
        while (capacity > 0 && remaining_ > 0) {
            if (offsetInCluster_ == bytesPerCluster) {
                if (const Status status = volume_.table_.next(cluster_, cluster_); status != Status::Ok)
                    return status;

                offsetInCluster_ = 0;
            }

            if (!volume_.geometry_.isValidCluster(cluster_))
                return Status::Corrupt; // the chain is shorter than the file

            const uint64_t offset = volume_.geometry_.offsetOf(cluster_) + offsetInCluster_;
            const uint32_t wanted = std::min(capacity, remaining_);
            uint32_t available = bytesPerCluster - offsetInCluster_;
            while (available < wanted) { // read clusters that follow each other on the drive at once
                uint32_t next;
                if (const Status status = volume_.table_.next(cluster_, next); status != Status::Ok)
                    return status;

                if (next != cluster_ + 1)
                    break;

                cluster_ = next;
                available += bytesPerCluster;
            }

            const uint32_t chunk = std::min(wanted, available);

            // The end of the last sector is not part of the file. Without it, that sector would be read separately.
            const uint64_t endOfSector = roundUp(offset + chunk, volume_.device_->sectorSize());
            const uint32_t bytesToRead = uint32_t(std::min<uint64_t>(endOfSector - offset, capacity));
            if (const Status status = readBytes(*volume_.device_, offset, target, bytesToRead); status != Status::Ok)
                return status;

            target += chunk;
            offsetInCluster_ = bytesPerCluster - (available - chunk); // behind the chunk, in its last cluster
            capacity -= chunk;
            remaining_ -= chunk;
            bytesRead += chunk;
        }

        return Status::Ok;
    }

private:
    FatxVolume& volume_;
    uint32_t cluster_;
    uint32_t offsetInCluster_ = 0;
    uint32_t size_;
    uint32_t remaining_;
};

class FatxFileWriter final : public FileWriter {
public:
    FatxFileWriter(FatxVolume& volume, const FatxVolume::Location& location)
        : volume_(volume), location_(location), offsetInCluster_(volume.geometry_.bytesPerCluster)
    {}

    ~FatxFileWriter() override
    {
        if (isCommitted_)
            return;

        // Best effort: when the drive is gone there is nothing left to tidy up.
        if (volume_.eraseEntry(location_) == Status::Ok)
            (void)volume_.table_.release(location_.entry.firstCluster);

        (void)volume_.flush();
    }

    Status write(const void* data, uint32_t size) override
    {
        if (size > UINT32_MAX - location_.entry.size)
            return Status::FileTooLarge;

        const uint32_t bytesPerCluster = volume_.geometry_.bytesPerCluster;
        const auto* source = static_cast<const uint8_t*>(data);
        while (size > 0) {
            if (offsetInCluster_ == bytesPerCluster) {
                if (const Status status = volume_.table_.allocate(cluster_, cluster_); status != Status::Ok)
                    return status;

                if (location_.entry.firstCluster == FATX_NO_CLUSTER)
                    location_.entry.firstCluster = cluster_;

                offsetInCluster_ = 0;
            }

            const uint32_t chunk = std::min(size, bytesPerCluster - offsetInCluster_);
            const uint64_t offset = volume_.geometry_.offsetOf(cluster_) + offsetInCluster_;
            if (const Status status = appendBytes(*volume_.device_, offset, source, chunk); status != Status::Ok)
                return status;

            source += chunk;
            offsetInCluster_ += chunk;
            location_.entry.size += chunk;
            size -= chunk;
        }

        return Status::Ok;
    }

    Status commit(const DateTime& modified, const Attributes& attributes) override
    {
        if (modified.isKnown())
            setModified(location_.entry, modified);

        setAttributeBits(location_.entry, attributes);

        // The entry goes last, so that an interruption leaves an empty file
        // behind rather than one that points at clusters it does not own.
        if (const Status status = volume_.table_.save(); status != Status::Ok)
            return status;
        if (const Status status = volume_.writeEntry(location_); status != Status::Ok)
            return status;
        if (const Status status = volume_.flush(); status != Status::Ok)
            return status;

        isCommitted_ = true;
        return Status::Ok;
    }

private:
    FatxVolume& volume_;
    FatxVolume::Location location_;
    uint32_t cluster_ = FATX_NO_CLUSTER;
    uint32_t offsetInCluster_; // starts "full", which makes the first write allocate
    bool isCommitted_ = false;
};

// ---- Mounting ---------------------------------------------------------------

Status FatxVolume::mount(std::shared_ptr<BlockDevice> device, FatxMedium medium, std::unique_ptr<Volume>& volume)
{
    std::vector<uint8_t> superblock(FATX_SUPERBLOCK_BYTES);
    if (const Status status = readBytes(*device, 0, superblock.data(), FATX_SUPERBLOCK_BYTES); status != Status::Ok)
        return status;
    if (std::memcmp(superblock.data(), "FATX", 4) != 0)
        return Status::Unsupported;

    const uint32_t sectorsPerCluster = readLittleEndian<uint32_t>(&superblock[SECTORS_PER_CLUSTER_OFFSET]);
    const uint32_t sectorBytes = medium == FatxMedium::MemoryUnit ? MEMORY_UNIT_SECTOR_BYTES : HARD_DRIVE_SECTOR_BYTES;
    if (!isPowerOfTwo(sectorsPerCluster) || sectorsPerCluster > MAX_CLUSTER_BYTES / sectorBytes)
        return Status::Corrupt;

    FatxGeometry geometry;
    geometry.bytesPerCluster = sectorsPerCluster * sectorBytes;
    geometry.rootCluster = readLittleEndian<uint32_t>(&superblock[ROOT_CLUSTER_OFFSET]);

    if (geometry.bytesPerCluster < device->sectorSize())
        return Status::Corrupt;

    // The table is sized as if clusters filled the entire partition, plus one
    // entry for the cluster 0 that does not exist.
    const uint64_t partitionBytes = device->sectorCount() * device->sectorSize();
    const uint64_t tableEntries = partitionBytes / geometry.bytesPerCluster + 1;
    geometry.hasWideEntries = tableEntries >= MIN_WIDE_TABLE_ENTRIES;
    geometry.dataOffset = FATX_SUPERBLOCK_BYTES
                        + roundUp(tableEntries * geometry.bytesPerTableEntry(), FATX_TABLE_PAGE_BYTES);
    if (geometry.dataOffset + geometry.bytesPerCluster > partitionBytes)
        return Status::Corrupt;

    geometry.clusterCount = uint32_t((partitionBytes - geometry.dataOffset) / geometry.bytesPerCluster);
    if (!geometry.isValidCluster(geometry.rootCluster))
        return Status::Corrupt;

    volume.reset(new FatxVolume(std::move(device), geometry, readLabel(superblock.data())));
    return Status::Ok;
}

FatxVolume::FatxVolume(std::shared_ptr<BlockDevice> device, const FatxGeometry& geometry, std::string label)
    : device_(std::move(device)), geometry_(geometry), table_(*device_, geometry_), label_(std::move(label))
{}

// ---- Public operations ------------------------------------------------------

Status FatxVolume::querySpace(SpaceInfo& space)
{
    uint32_t freeClusters;
    if (const Status status = table_.countFree(freeClusters); status != Status::Ok)
        return status;

    space.totalBytes = uint64_t(geometry_.clusterCount) * geometry_.bytesPerCluster;
    space.freeBytes = uint64_t(freeClusters) * geometry_.bytesPerCluster;
    return Status::Ok;
}

Status FatxVolume::list(const std::string& folder, std::vector<Entry>& entries)
{
    entries.clear();

    uint32_t folderCluster;
    if (const Status status = findFolder(folder, folderCluster); status != Status::Ok)
        return status;

    return visitEntries(folderCluster, [&entries](const Location& slot) {
        Entry entry = describeEntry(slot.entry);
        if (path::isUsableName(entry.name))
            entries.push_back(std::move(entry));

        return true;
    });
}

Status FatxVolume::stat(const std::string& path, Entry& entry)
{
    if (path::isRoot(path)) {
        entry = {};
        entry.isFolder = true;
        return Status::Ok;
    }

    Location location;
    if (const Status status = find(path, location); status != Status::Ok)
        return status;

    entry = describeEntry(location.entry);
    entry.allocatedBytes = roundUp(entry.size, geometry_.bytesPerCluster);
    return Status::Ok;
}

Status FatxVolume::openFile(const std::string& path, std::unique_ptr<FileReader>& reader)
{
    Location location;
    if (const Status status = find(path, location); status != Status::Ok)
        return status;
    if (isFolder(location.entry))
        return Status::AccessDenied;

    reader = std::make_unique<FatxFileReader>(*this, location.entry);
    return Status::Ok;
}

Status FatxVolume::createFile(const std::string& path, uint64_t expectedSize, std::unique_ptr<FileWriter>& writer)
{
    if (!isWritable())
        return Status::ReadOnly;
    if (!isLegalName(path::nameOf(path), FATX_NAME_RULES))
        return Status::InvalidName;
    if (const Status status = checkRoomFor(expectedSize); status != Status::Ok)
        return status;

    uint32_t folderCluster;
    if (const Status status = findFolder(path::parentOf(path), folderCluster); status != Status::Ok)
        return status;

    Location location;
    location.entry = makeEntry(path::nameOf(path), 0, FATX_NO_CLUSTER);
    if (const Status status = insertEntry(folderCluster, location); status != Status::Ok)
        return status;

    writer = std::make_unique<FatxFileWriter>(*this, location);
    return Status::Ok;
}

Status FatxVolume::createFolder(const std::string& path)
{
    if (!isWritable())
        return Status::ReadOnly;
    if (!isLegalName(path::nameOf(path), FATX_NAME_RULES))
        return Status::InvalidName;

    uint32_t parentCluster;
    if (const Status status = findFolder(path::parentOf(path), parentCluster); status != Status::Ok)
        return status;

    uint32_t cluster;
    if (const Status status = createChainForFolder(cluster); status != Status::Ok)
        return status;

    Location location;
    location.entry = makeEntry(path::nameOf(path), ATTRIBUTE_FOLDER, cluster);
    if (const Status status = insertEntry(parentCluster, location); status != Status::Ok) {
        (void)table_.release(cluster);
        (void)flush();
        return status;
    }

    return flush();
}

Status FatxVolume::remove(const std::string& path)
{
    if (!isWritable())
        return Status::ReadOnly;

    Location location;
    if (const Status status = find(path, location); status != Status::Ok)
        return status;
    if (Attributes::fromBits(location.entry.attributes).readOnly)
        return Status::AccessDenied;

    if (isFolder(location.entry)) {
        bool isEmpty;
        if (const Status status = isFolderEmpty(location.entry.firstCluster, isEmpty); status != Status::Ok)
            return status;
        if (!isEmpty)
            return Status::DirectoryNotEmpty;
    }

    if (const Status status = eraseEntry(location); status != Status::Ok)
        return status;
    if (const Status status = table_.release(location.entry.firstCluster); status != Status::Ok)
        return status;

    return flush();
}

Status FatxVolume::rename(const std::string& from, const std::string& to)
{
    if (!isWritable())
        return Status::ReadOnly;

    const std::string newName = path::nameOf(to);
    if (!isLegalName(newName, FATX_NAME_RULES))
        return Status::InvalidName;
    if (path::isInside(to, from))
        return Status::IntoItself;

    Location source;
    if (const Status status = find(from, source); status != Status::Ok)
        return status;

    uint32_t targetFolder;
    if (const Status status = findFolder(path::parentOf(to), targetFolder); status != Status::Ok)
        return status;

    if (text::equalsIgnoringCase(path::parentOf(from), path::parentOf(to))) {
        Location existing;
        const Status status = findInFolder(targetFolder, newName, existing);
        if (status == Status::Ok && existing.offset != source.offset)
            return Status::AlreadyExists;
        if (status != Status::Ok && status != Status::NotFound)
            return status;

        setName(source.entry, newName);
        if (const Status written = writeEntry(source); written != Status::Ok)
            return written;

        return flush();
    }

    Location target = source;
    setName(target.entry, newName);

    // If the drive was pulled out during an earlier attempt, or if it failed twice, the item has both names.
    // Then `target` becomes the entry that is there already, so that it can be taken away again below.
    const auto hasNewName = [&] {
        return find(to, target) == Status::Ok && target.entry.firstCluster == source.entry.firstCluster
            && target.entry.firstCluster != FATX_NO_CLUSTER && target.offset != source.offset;
    };

    Status status = insertEntry(targetFolder, target);
    if (status == Status::AlreadyExists && hasNewName())
        status = Status::Ok;

    if (status != Status::Ok)
        return status;

    status = deleteEntry(source);
    if (status == Status::Ok)
        status = flush();

    // If the drive has failed halfway, the item has two names. Removing one of them later would free
    // the clusters of both, so the new one is taken away again.
    if (status != Status::Ok && find(from, source) == Status::Ok) {
        (void)deleteEntry(target);
        (void)flush();
    }

    return status;
}

Status FatxVolume::setAttributes(const std::string& path, const Attributes& attributes)
{
    if (!isWritable())
        return Status::ReadOnly;

    Location location;
    if (const Status status = find(path, location); status != Status::Ok)
        return status;

    setAttributeBits(location.entry, attributes);
    if (const Status status = writeEntry(location); status != Status::Ok)
        return status;

    return flush();
}

// ---- Directory handling -----------------------------------------------------

Status FatxVolume::visitSlots(uint32_t folderCluster, const SlotVisitor& visit)
{
    uint8_t block[DIRECTORY_BLOCK_BYTES];
    const uint32_t blockBytes = std::min(DIRECTORY_BLOCK_BYTES, geometry_.bytesPerCluster);
    uint32_t visitedBytes = 0;

    for (uint32_t cluster = folderCluster; cluster != FATX_NO_CLUSTER;) {
        if (!geometry_.isValidCluster(cluster) || visitedBytes >= MAX_READABLE_FOLDER_BYTES)
            return Status::Corrupt;

        const uint64_t clusterOffset = geometry_.offsetOf(cluster);
        for (uint32_t position = 0; position < geometry_.bytesPerCluster; position += blockBytes) {
            if (const Status status = readBytes(*device_, clusterOffset + position, block, blockBytes);
                status != Status::Ok)
                return status;

            for (uint32_t slotOffset = 0; slotOffset < blockBytes; slotOffset += ENTRY_BYTES) {
                Location slot;
                std::memcpy(&slot.entry, block + slotOffset, ENTRY_BYTES);
                slot.offset = clusterOffset + position + slotOffset;

                if (!visit(slot))
                    return Status::Ok;
            }
        }

        visitedBytes += geometry_.bytesPerCluster;

        if (const Status status = table_.next(cluster, cluster); status != Status::Ok)
            return status;
    }

    return Status::Ok;
}

Status FatxVolume::visitEntries(uint32_t folderCluster, const SlotVisitor& visit)
{
    return visitSlots(folderCluster, [&visit](const Location& slot) {
        if (isEnd(slot.entry))
            return false;
        return isInUse(slot.entry) ? visit(slot) : true;
    });
}

Status FatxVolume::findInFolder(uint32_t folderCluster, const std::string& name, Location& location)
{
    // Compares names as they are stored. To convert each one of a large folder, for every new file, would take seconds.
    const std::string stored = text::toWindows1252(name);
    const bool canExist = text::fromWindows1252(stored.data(), stored.size()) == name;

    bool isFound = false;
    const Status status = visitEntries(folderCluster, [&](const Location& slot) {
        isFound = canExist && text::equalsIgnoringCase({slot.entry.name, slot.entry.nameLength}, stored);
        if (isFound)
            location = slot;

        return !isFound;
    });
    return status == Status::Ok && !isFound ? Status::NotFound : status;
}

Status FatxVolume::find(const std::string& path, Location& location)
{
    uint32_t folderCluster;
    if (const Status status = findFolder(path::parentOf(path), folderCluster); status != Status::Ok)
        return status;

    return findInFolder(folderCluster, path::nameOf(path), location);
}

Status FatxVolume::findFolder(const std::string& path, uint32_t& folderCluster)
{
    folderCluster = geometry_.rootCluster;
    for (const std::string& name : path::split(path)) {
        Location location;
        if (const Status status = findInFolder(folderCluster, name, location); status != Status::Ok)
            return status;
        if (!isFolder(location.entry))
            return Status::NotFound;

        folderCluster = location.entry.firstCluster;
    }

    return Status::Ok;
}

Status FatxVolume::isFolderEmpty(uint32_t folderCluster, bool& isEmpty)
{
    isEmpty = true;
    return visitEntries(folderCluster, [&isEmpty](const Location&) {
        isEmpty = false;
        return false; // one is enough
    });
}

// Stores `location.entry`, which has a legal name, in the first unused slot of the folder and fills in its offset.
Status FatxVolume::insertEntry(uint32_t folderCluster, Location& location)
{
    Location existing;
    if (const Status status = findInFolder(folderCluster, nameOf(location.entry), existing); status != Status::NotFound)
        return status == Status::Ok ? Status::AlreadyExists : status;

    uint32_t folderBytes = 0;
    bool isFound = false;
    bool wasEnd = false;
    Status status = visitSlots(folderCluster, [&](const Location& slot) {
        folderBytes += ENTRY_BYTES;
        wasEnd = isEnd(slot.entry);
        isFound = wasEnd || slot.entry.nameLength == SLOT_DELETED;
        if (isFound)
            location.offset = slot.offset;

        return !isFound;
    });
    if (status != Status::Ok)
        return status;

    if (!isFound) {
        if (folderBytes >= MAX_FOLDER_BYTES)
            return Status::DirectoryFull;

        uint32_t lastCluster = folderCluster;
        for (uint32_t next = folderCluster; next != FATX_NO_CLUSTER;) {
            lastCluster = next;

            if (status = table_.next(next, next); status != Status::Ok)
                return status;
        }

        // The new cluster becomes a part of the folder last, or its old contents could be taken for files.
        uint32_t newCluster;
        if (status = createChainForFolder(newCluster); status != Status::Ok)
            return status;
        if (status = device_->flush(); status != Status::Ok)
            return status;
        if (status = table_.append(lastCluster, newCluster); status != Status::Ok)
            return status;

        location.offset = geometry_.offsetOf(newCluster);
    }

    // When the end marker is overwritten, the slot behind it has to become the new end.
    const uint64_t nextOffset = location.offset + ENTRY_BYTES;
    const bool isLastInCluster = (nextOffset - geometry_.dataOffset) % geometry_.bytesPerCluster == 0;
    if (wasEnd && !isLastInCluster) {
        Location next;
        next.offset = nextOffset;
        if (status = readBytes(*device_, next.offset, &next.entry, ENTRY_BYTES); status != Status::Ok)
            return status;

        if (!isEnd(next.entry)) {
            next.entry.nameLength = SLOT_END;
            if (status = writeEntry(next); status != Status::Ok)
                return status;
        }
    }

    // No entry may be on the drive before its clusters are taken, and before the folder has a place for it.
    if (status = table_.save(); status != Status::Ok)
        return status;

    return writeEntry(location);
}

// Allocates a cluster full of end markers, for a new folder or for one that becomes larger.
Status FatxVolume::createChainForFolder(uint32_t& cluster)
{
    if (const Status status = table_.allocate(FATX_NO_CLUSTER, cluster); status != Status::Ok)
        return status;

    uint8_t block[DIRECTORY_BLOCK_BYTES];
    std::memset(block, SLOT_END, sizeof block);
    const uint32_t blockBytes = std::min(DIRECTORY_BLOCK_BYTES, geometry_.bytesPerCluster);
    for (uint32_t position = 0; position < geometry_.bytesPerCluster; position += blockBytes) {
        const uint64_t offset = geometry_.offsetOf(cluster) + position;
        if (const Status status = writeBytes(*device_, offset, block, blockBytes); status != Status::Ok)
            return status;
    }

    return Status::Ok;
}

Status FatxVolume::writeEntry(const Location& location)
{
    return writeBytes(*device_, location.offset, &location.entry, ENTRY_BYTES);
}

Status FatxVolume::deleteEntry(Location location)
{
    location.entry.nameLength = SLOT_DELETED;
    return writeEntry(location);
}

// Has to come before the clusters of the item are released. If that fails or is interrupted, it costs some free
// space, but never leaves an entry on the drive that points at clusters given to another file.
Status FatxVolume::eraseEntry(const Location& location)
{
    if (const Status status = deleteEntry(location); status != Status::Ok)
        return status;
    return device_->flush();
}

Status FatxVolume::flush()
{
    return table_.flush();
}
