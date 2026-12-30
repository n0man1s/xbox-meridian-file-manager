// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/partition_table.h"

#include "core/arithmetic.h"
#include "core/byte_order.h"

#include <algorithm>
#include <cstring>

namespace {

constexpr uint32_t BOOT_SIGNATURE_OFFSET = 510;
constexpr uint16_t BOOT_SIGNATURE = 0xAA55;
constexpr char FATX_SIGNATURE[] = "FATX";

using Sector = std::vector<uint8_t>;

Status readSector(BlockDevice& device, uint64_t sector, Sector& data)
{
    data.resize(device.sectorSize());
    return sector < device.sectorCount() ? device.read(sector, 1, data.data()) : Status::Corrupt;
}

bool hasBootSignature(const Sector& sector)
{
    return readLittleEndian<uint16_t>(&sector[BOOT_SIGNATURE_OFFSET]) == BOOT_SIGNATURE;
}

// Drops partitions outside the disk and shortens those that run over its end.
void addPartition(const BlockDevice& disk, Partition partition, std::vector<Partition>& partitions)
{
    if (partition.firstSector == 0 || partition.firstSector >= disk.sectorCount() || partition.sectorCount == 0)
        return;

    partition.sectorCount = std::min(partition.sectorCount, disk.sectorCount() - partition.firstSector);
    partitions.push_back(partition);
}

// ---- File system signatures -------------------------------------------------

// FAT has no reliable signature, so this checks that the boot sector's geometry
// fields make sense together. Boot code of an MBR never passes.
bool looksLikeFat(const Sector& sector)
{
    const bool hasJump = (sector[0] == 0xEB && sector[2] == 0x90) || sector[0] == 0xE9;
    const uint16_t bytesPerSector = readLittleEndian<uint16_t>(&sector[11]);
    const uint8_t sectorsPerCluster = sector[13];
    const uint16_t reservedSectors = readLittleEndian<uint16_t>(&sector[14]);
    const uint8_t fatCount = sector[16];
    const uint8_t mediaType = sector[21];
    const bool hasSize = readLittleEndian<uint16_t>(&sector[19]) != 0 || readLittleEndian<uint32_t>(&sector[32]) != 0;

    return hasJump && bytesPerSector == sector.size() && isPowerOfTwo(sectorsPerCluster) && reservedSectors != 0
        && (fatCount == 1 || fatCount == 2) && (mediaType == 0xF0 || mediaType >= 0xF8) && hasSize;
}

bool hasOemName(const Sector& sector, const char (&name)[9])
{
    return std::memcmp(&sector[3], name, 8) == 0;
}

FileSystemType recognizeFileSystem(const Sector& firstSector)
{
    if (std::memcmp(firstSector.data(), FATX_SIGNATURE, 4) == 0)
        return FileSystemType::Fatx;
    if (!hasBootSignature(firstSector))
        return FileSystemType::Unknown;
    if (hasOemName(firstSector, "EXFAT   "))
        return FileSystemType::ExFat;
    if (hasOemName(firstSector, "NTFS    "))
        return FileSystemType::Ntfs;
    return looksLikeFat(firstSector) ? FileSystemType::Fat : FileSystemType::Unknown;
}

// ---- Xbox hard drive --------------------------------------------------------

constexpr uint64_t XBOX_SECTOR_SIZE = 512;
constexpr char XBOX_TABLE_MAGIC[] = "****PARTINFO****";
constexpr uint32_t XBOX_TABLE_ENTRIES_OFFSET = 48;
constexpr uint32_t XBOX_TABLE_ENTRY_SIZE = 32;
constexpr uint32_t XBOX_TABLE_ENTRY_COUNT = 14;
constexpr uint32_t XBOX_ENTRY_IN_USE = 0x80000000;

// Used by drives without a table: E, C, X, Y, Z and F, which takes the rest of the disk.
constexpr Partition XBOX_STANDARD_LAYOUT[] = {
    {0x55F400, 0x9896B0}, {0x465400, 0xFA000},  {0x400, 0x177000},
    {0x177400, 0x177000}, {0x2EE400, 0x177000}, {0xEE8AB0, UINT64_MAX},
};

Status findXboxPartitions(BlockDevice& disk, const Sector& firstSector, std::vector<Partition>& partitions,
                          PartitionScheme& scheme)
{
    if (disk.sectorSize() != XBOX_SECTOR_SIZE)
        return Status::Ok;

    if (std::memcmp(firstSector.data(), XBOX_TABLE_MAGIC, sizeof XBOX_TABLE_MAGIC - 1) == 0) {
        scheme = PartitionScheme::Xbox;

        for (uint32_t i = 0; i < XBOX_TABLE_ENTRY_COUNT; ++i) {
            const uint8_t* entry = &firstSector[XBOX_TABLE_ENTRIES_OFFSET + i * XBOX_TABLE_ENTRY_SIZE];
            if (readLittleEndian<uint32_t>(entry + 16) & XBOX_ENTRY_IN_USE)
                addPartition(disk, {readLittleEndian<uint32_t>(entry + 20), readLittleEndian<uint32_t>(entry + 24)},
                             partitions);
        }

        return Status::Ok;
    }

    const uint64_t dataPartition = XBOX_STANDARD_LAYOUT[0].firstSector;
    if (disk.sectorCount() <= dataPartition)
        return Status::Ok;

    Sector superblock;
    if (const Status status = readSector(disk, dataPartition, superblock); status != Status::Ok)
        return status;

    if (std::memcmp(superblock.data(), FATX_SIGNATURE, 4) == 0) {
        scheme = PartitionScheme::Xbox;
        partitions = standardXboxPartitions(disk);
    }

    return Status::Ok;
}

// ---- GPT --------------------------------------------------------------------

constexpr char GPT_SIGNATURE[] = "EFI PART";
constexpr uint32_t GPT_MIN_HEADER_SIZE = 92;
constexpr uint32_t GPT_MIN_ENTRY_SIZE = 128;
constexpr uint32_t GPT_MAX_ENTRY_COUNT = 1024;

constexpr uint8_t GPT_BASIC_DATA[16] = {0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
                                        0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7};

// Partitions that computers hide from their users.
constexpr uint8_t GPT_EFI_SYSTEM[16] = {0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
                                        0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B};
constexpr uint8_t GPT_MICROSOFT_RESERVED[16] = {0x16, 0xE3, 0xC9, 0xE3, 0x5C, 0x0B, 0xB8, 0x4D,
                                                0x81, 0x7D, 0xF9, 0x2D, 0xF0, 0x02, 0x15, 0xAE};

uint32_t crc32(const uint8_t* data, size_t size)
{
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320 : 0);
    }

    return ~crc;
}

struct GptHeader {
    uint64_t firstEntrySector;
    uint32_t entryCount;
    uint32_t entrySize;
    uint32_t entriesCrc;
};

// Returns false when the header fails validation.
bool parseGptHeader(Sector& sector, uint64_t location, GptHeader& header)
{
    if (std::memcmp(sector.data(), GPT_SIGNATURE, 8) != 0)
        return false;

    const uint32_t headerSize = readLittleEndian<uint32_t>(&sector[12]);
    if (headerSize < GPT_MIN_HEADER_SIZE || headerSize > sector.size())
        return false;

    const uint32_t expectedCrc = readLittleEndian<uint32_t>(&sector[16]);
    writeLittleEndian<uint32_t>(&sector[16], 0); // the checksum counts its own field as zero
    if (crc32(sector.data(), headerSize) != expectedCrc || readLittleEndian<uint64_t>(&sector[24]) != location)
        return false;

    header.firstEntrySector = readLittleEndian<uint64_t>(&sector[72]);
    header.entryCount = readLittleEndian<uint32_t>(&sector[80]);
    header.entrySize = readLittleEndian<uint32_t>(&sector[84]);
    header.entriesCrc = readLittleEndian<uint32_t>(&sector[88]);
    return header.entryCount <= GPT_MAX_ENTRY_COUNT && header.entrySize >= GPT_MIN_ENTRY_SIZE
        && header.entrySize <= sector.size();
}

// Corrupt means that this copy of the table cannot be used.
Status readGpt(BlockDevice& disk, uint64_t headerSector, std::vector<Partition>& partitions)
{
    Sector sector;
    if (const Status status = readSector(disk, headerSector, sector); status != Status::Ok)
        return status;

    GptHeader header;
    if (!parseGptHeader(sector, headerSector, header))
        return Status::Corrupt;

    const uint32_t tableSectors = (header.entryCount * header.entrySize + disk.sectorSize() - 1) / disk.sectorSize();
    if (header.firstEntrySector >= disk.sectorCount() || tableSectors > disk.sectorCount() - header.firstEntrySector)
        return Status::Corrupt;

    std::vector<uint8_t> table(size_t(tableSectors) * disk.sectorSize());
    if (const Status status = disk.read(header.firstEntrySector, tableSectors, table.data()); status != Status::Ok)
        return status;
    if (crc32(table.data(), size_t(header.entryCount) * header.entrySize) != header.entriesCrc)
        return Status::Corrupt;

    constexpr uint8_t UNUSED_TYPE[16] = {};
    std::vector<Partition> hidden;
    for (uint32_t i = 0; i < header.entryCount; ++i) {
        const uint8_t* entry = &table[size_t(i) * header.entrySize];
        const auto hasType = [entry](const uint8_t(&type)[16]) { return std::memcmp(entry, type, sizeof type) == 0; };
        const uint64_t first = readLittleEndian<uint64_t>(entry + 32);
        const uint64_t last = readLittleEndian<uint64_t>(entry + 40);
        if (hasType(UNUSED_TYPE) || hasType(GPT_MICROSOFT_RESERVED) || last < first)
            continue;

        addPartition(disk, {first, last - first + 1}, hasType(GPT_EFI_SYSTEM) ? hidden : partitions);
    }

    if (partitions.empty())
        partitions = std::move(hidden); // a boot stick may consist of nothing else

    return Status::Ok;
}

// Random enough to be a GUID that nobody else has. `number` changes, so that the next one is different.
void writeGuid(uint8_t* guid, uint64_t& number)
{
    for (int half = 0; half < 2; ++half) { // the "SplitMix64" generator
        number += 0x9E3779B97F4A7C15;
        uint64_t mixed = number;
        mixed = (mixed ^ mixed >> 30) * 0xBF58476D1CE4E5B9;
        mixed = (mixed ^ mixed >> 27) * 0x94D049BB133111EB;
        writeLittleEndian<uint64_t>(guid + half * 8, mixed ^ mixed >> 31);
    }

    guid[7] = uint8_t((guid[7] & 0x0F) | 0x40); // version 4: a random one
    guid[8] = uint8_t((guid[8] & 0x3F) | 0x80);
}

// Writes both copies of a GPT, but not the MBR in front of it, without which nobody looks for one.
Status writeGpt(BlockDevice& disk, const Partition& partition, uint64_t uniqueNumber)
{
    constexpr uint32_t ENTRY_COUNT = 128;
    const uint32_t sectorSize = disk.sectorSize();
    const uint32_t tableSectors = ENTRY_COUNT * GPT_MIN_ENTRY_SIZE / sectorSize;
    const uint64_t lastSector = disk.sectorCount() - 1;

    std::vector<uint8_t> table(ENTRY_COUNT * GPT_MIN_ENTRY_SIZE);
    std::memcpy(&table[0], GPT_BASIC_DATA, sizeof GPT_BASIC_DATA);
    writeGuid(&table[16], uniqueNumber);
    writeLittleEndian<uint64_t>(&table[32], partition.firstSector);
    writeLittleEndian<uint64_t>(&table[40], partition.firstSector + partition.sectorCount - 1);

    Sector header(sectorSize);
    std::memcpy(&header[0], GPT_SIGNATURE, 8);
    writeLittleEndian<uint32_t>(&header[8], 0x00010000); // version 1.0
    writeLittleEndian<uint32_t>(&header[12], GPT_MIN_HEADER_SIZE);
    writeLittleEndian<uint64_t>(&header[40], 2 + tableSectors);               // the first sector for partitions
    writeLittleEndian<uint64_t>(&header[48], lastSector - tableSectors - 1); // and the last one
    writeGuid(&header[56], uniqueNumber);
    writeLittleEndian<uint32_t>(&header[80], ENTRY_COUNT);
    writeLittleEndian<uint32_t>(&header[84], GPT_MIN_ENTRY_SIZE);
    writeLittleEndian<uint32_t>(&header[88], crc32(table.data(), table.size()));

    const auto writeCopy = [&](uint64_t headerSector, uint64_t otherHeaderSector, uint64_t tableSector) {
        writeLittleEndian<uint32_t>(&header[16], 0); // the checksum counts its own field as zero
        writeLittleEndian<uint64_t>(&header[24], headerSector);
        writeLittleEndian<uint64_t>(&header[32], otherHeaderSector);
        writeLittleEndian<uint64_t>(&header[72], tableSector);
        writeLittleEndian<uint32_t>(&header[16], crc32(header.data(), GPT_MIN_HEADER_SIZE));

        const Status status = disk.write(tableSector, tableSectors, table.data());
        return status == Status::Ok ? disk.write(headerSector, 1, header.data()) : status;
    };

    const Status status = writeCopy(lastSector, 1, lastSector - tableSectors);
    return status == Status::Ok ? writeCopy(1, lastSector, 2) : status;
}

// ---- MBR --------------------------------------------------------------------

constexpr uint32_t MBR_TABLE_OFFSET = 446;
constexpr uint32_t MBR_ENTRY_SIZE = 16;
constexpr uint32_t MBR_ENTRY_COUNT = 4;
constexpr uint32_t MBR_DISK_NUMBER_OFFSET = 440;
constexpr uint8_t MBR_TYPE_GPT = 0xEE;
constexpr uint8_t MBR_TYPE_EXFAT_OR_NTFS = 0x07;
constexpr uint8_t MBR_TYPE_FAT32 = 0x0C;
constexpr uint32_t MAX_LOGICAL_PARTITIONS = 32; // guards against chains that loop

struct MbrEntry {
    uint8_t type;
    uint32_t firstSector;
    uint32_t sectorCount;

    bool isExtended() const { return type == 0x05 || type == 0x0F || type == 0x85; }
    bool isUsed() const { return type != 0 && sectorCount != 0; }
};

MbrEntry readMbrEntry(const Sector& sector, uint32_t index)
{
    const uint8_t* entry = &sector[MBR_TABLE_OFFSET + index * MBR_ENTRY_SIZE];
    return {entry[4], readLittleEndian<uint32_t>(entry + 8), readLittleEndian<uint32_t>(entry + 12)};
}

// Logical partitions form a linked list. Each link describes one partition
// relative to itself, and the next link relative to the start of the list.
Status readLogicalPartitions(BlockDevice& disk, uint64_t listStart, std::vector<Partition>& partitions)
{
    uint64_t link = listStart;
    for (uint32_t i = 0; i < MAX_LOGICAL_PARTITIONS; ++i) {
        Sector sector;
        if (link >= disk.sectorCount())
            return Status::Ok;
        if (const Status status = readSector(disk, link, sector); status != Status::Ok)
            return status;
        if (!hasBootSignature(sector))
            return Status::Ok;

        const MbrEntry partition = readMbrEntry(sector, 0);
        if (partition.isUsed())
            addPartition(disk, {link + partition.firstSector, partition.sectorCount}, partitions);

        const MbrEntry next = readMbrEntry(sector, 1);
        if (!next.isUsed() || !next.isExtended())
            return Status::Ok;

        link = listStart + next.firstSector;
    }

    return Status::Ok;
}

Status readMbr(BlockDevice& disk, const Sector& firstSector, std::vector<Partition>& partitions,
               PartitionScheme& scheme)
{
    for (uint32_t i = 0; i < MBR_ENTRY_COUNT; ++i) {
        const MbrEntry entry = readMbrEntry(firstSector, i);
        if (!entry.isUsed())
            continue;

        scheme = PartitionScheme::Mbr;
        if (entry.type == MBR_TYPE_GPT) {
            scheme = PartitionScheme::Gpt;
            partitions.clear();
            const Status status = readGpt(disk, 1, partitions);
            if (status == Status::Ok || status == Status::DeviceRemoved)
                return status;

            const Status backupStatus = readGpt(disk, disk.sectorCount() - 1, partitions);
            if (backupStatus != Status::Corrupt)
                return backupStatus;

            return status == Status::Corrupt ? Status::Ok : status; // a read error matters more than a missing backup
        }

        if (entry.isExtended()) {
            if (const Status status = readLogicalPartitions(disk, entry.firstSector, partitions); status != Status::Ok)
                return status;
        } else {
            addPartition(disk, {entry.firstSector, entry.sectorCount}, partitions);
        }
    }

    return Status::Ok;
}

} // namespace

const char* nameOf(PartitionScheme scheme)
{
    switch (scheme) {
    case PartitionScheme::None: return "no partitions";
    case PartitionScheme::Mbr:  return "MBR";
    case PartitionScheme::Gpt:  return "GPT";
    case PartitionScheme::Xbox: return "Xbox";
    }

    return "";
}

Status identifyFileSystem(BlockDevice& device, FileSystemType& type)
{
    Sector firstSector;
    const Status status = readSector(device, 0, firstSector);
    type = status == Status::Ok ? recognizeFileSystem(firstSector) : FileSystemType::Unknown;
    return status;
}

Status findPartitions(BlockDevice& disk, std::vector<Partition>& partitions, PartitionScheme& scheme)
{
    partitions.clear();
    scheme = PartitionScheme::None;
    const Partition wholeDisk = {0, disk.sectorCount()};

    Sector firstSector;
    if (const Status status = readSector(disk, 0, firstSector); status != Status::Ok)
        return status;

    if (recognizeFileSystem(firstSector) != FileSystemType::Unknown) {
        partitions.push_back(wholeDisk);
        return Status::Ok;
    }

    const Status status = hasBootSignature(firstSector) ? readMbr(disk, firstSector, partitions, scheme)
                                                        : findXboxPartitions(disk, firstSector, partitions, scheme);

    if (partitions.empty()) {
        partitions.push_back(wholeDisk);

        // What looked like a table without a usable entry may be the boot sector of an unknown file system.
        if (scheme == PartitionScheme::Mbr)
            scheme = PartitionScheme::None;
    }

    return status;
}

std::vector<Partition> standardXboxPartitions(const BlockDevice& disk)
{
    std::vector<Partition> partitions;
    for (const Partition& partition : XBOX_STANDARD_LAYOUT)
        addPartition(disk, partition, partitions);

    return partitions;
}

Status writeEmptyPartitionTable(BlockDevice& disk)
{
    Sector sector(disk.sectorSize());
    writeLittleEndian<uint16_t>(&sector[BOOT_SIGNATURE_OFFSET], BOOT_SIGNATURE);
    return disk.write(0, 1, sector.data());
}

Status writePartitionTable(BlockDevice& disk, const Partition& partition, FileSystemType type, uint64_t uniqueNumber)
{
    const bool isGpt = disk.sectorCount() > UINT32_MAX; // an MBR has 32 bits for the number of a sector
    if (isGpt) {
        if (const Status status = writeGpt(disk, partition, uniqueNumber); status != Status::Ok)
            return status;
    }

    // With a GPT, the MBR only says that the disk is in use, for programs that do not know GPTs.
    const uint32_t firstSector = isGpt ? 1 : uint32_t(partition.firstSector);
    const uint32_t sectorCount = isGpt ? UINT32_MAX : uint32_t(partition.sectorCount);

    Sector sector(disk.sectorSize());
    uint8_t* const entry = &sector[MBR_TABLE_OFFSET];
    std::memcpy(entry + 1, "\xFE\xFF\xFF", 3); // cylinders, heads and sectors are obsolete. This means "see below".
    entry[4] = isGpt ? MBR_TYPE_GPT : type == FileSystemType::Fat ? MBR_TYPE_FAT32 : MBR_TYPE_EXFAT_OR_NTFS;
    std::memcpy(entry + 5, "\xFE\xFF\xFF", 3);
    writeLittleEndian<uint32_t>(entry + 8, firstSector);
    writeLittleEndian<uint32_t>(entry + 12, sectorCount);

    if (!isGpt)
        writeLittleEndian<uint32_t>(&sector[MBR_DISK_NUMBER_OFFSET], uint32_t(uniqueNumber ^ uniqueNumber >> 32));

    writeLittleEndian<uint16_t>(&sector[BOOT_SIGNATURE_OFFSET], BOOT_SIGNATURE);
    return disk.write(0, 1, sector.data());
}
