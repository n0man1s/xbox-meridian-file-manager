// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/fatx_table.h"

#include "core/arithmetic.h"
#include "core/byte_access.h"
#include "core/byte_order.h"

#include <algorithm>

namespace {

constexpr uint32_t PAGE_BYTES = FATX_TABLE_PAGE_BYTES;
constexpr uint32_t NO_PAGE = UINT32_MAX;
constexpr uint32_t UNKNOWN_COUNT = UINT32_MAX;

constexpr uint32_t ENTRY_FREE = 0;
constexpr uint32_t ENTRY_LAST = 0xFFFFFFFF;       // written as 0xFFFF in narrow tables
constexpr uint32_t FIRST_LAST_MARKER = 0xFFFFFFF8; // this value and above end a chain

uint64_t offsetOfPage(uint32_t page)
{
    return FATX_SUPERBLOCK_BYTES + uint64_t(page) * PAGE_BYTES;
}

} // namespace

FatxTable::FatxTable(BlockDevice& device, const FatxGeometry& geometry)
    : device_(device),
      geometry_(geometry),
      entriesPerPage_(PAGE_BYTES / geometry.bytesPerTableEntry()),
      page_(PAGE_BYTES),
      loadedPage_(NO_PAGE),
      freeClusters_(UNKNOWN_COUNT)
{}

// Narrow values are widened so that the end-of-chain markers of both formats compare alike.
uint32_t FatxTable::entryAt(uint32_t index) const
{
    if (geometry_.hasWideEntries)
        return readLittleEndian<uint32_t>(&page_[index * 4]);

    const uint16_t value = readLittleEndian<uint16_t>(&page_[index * 2]);
    return value >= 0xFFF0 ? 0xFFFF0000 | value : value;
}

void FatxTable::setEntryAt(uint32_t index, uint32_t value)
{
    if (geometry_.hasWideEntries)
        writeLittleEndian<uint32_t>(&page_[index * 4], value);
    else
        writeLittleEndian<uint16_t>(&page_[index * 2], uint16_t(value));
}

Status FatxTable::load(uint32_t page)
{
    if (page == loadedPage_)
        return Status::Ok;
    if (const Status status = save(); status != Status::Ok)
        return status;

    loadedPage_ = NO_PAGE;

    if (const Status status = readBytes(device_, offsetOfPage(page), page_.data(), PAGE_BYTES); status != Status::Ok)
        return status;

    loadedPage_ = page;
    return Status::Ok;
}

Status FatxTable::save()
{
    return isChanged() ? flush() : Status::Ok;
}

Status FatxTable::flush()
{
    if (isChanged()) {
        const uint32_t sectorSize = device_.sectorSize();
        const uint32_t begin = changeBegin_ / sectorSize * sectorSize;
        const uint32_t end = uint32_t(roundUp(changeEnd_, sectorSize));
        const Status status = writeBytes(device_, offsetOfPage(loadedPage_) + begin, &page_[begin], end - begin);
        if (status != Status::Ok)
            return status;
    }

    if (const Status status = device_.flush(); status != Status::Ok)
        return status;

    changeBegin_ = PAGE_BYTES;
    changeEnd_ = 0;
    return Status::Ok;
}

Status FatxTable::readEntry(uint32_t cluster, uint32_t& value)
{
    if (!geometry_.isValidCluster(cluster))
        return Status::Corrupt;
    if (const Status status = load(cluster / entriesPerPage_); status != Status::Ok)
        return status;

    value = entryAt(cluster % entriesPerPage_);
    return Status::Ok;
}

Status FatxTable::writeEntry(uint32_t cluster, uint32_t value)
{
    if (!geometry_.isValidCluster(cluster))
        return Status::Corrupt;
    if (const Status status = load(cluster / entriesPerPage_); status != Status::Ok)
        return status;

    const uint32_t index = cluster % entriesPerPage_;
    setEntryAt(index, value);

    const uint32_t offset = index * geometry_.bytesPerTableEntry();
    changeBegin_ = std::min(changeBegin_, offset);
    changeEnd_ = std::max(changeEnd_, offset + geometry_.bytesPerTableEntry());
    return Status::Ok;
}

Status FatxTable::next(uint32_t cluster, uint32_t& nextCluster)
{
    uint32_t value;
    if (const Status status = readEntry(cluster, value); status != Status::Ok)
        return status;

    if (value >= FIRST_LAST_MARKER) {
        nextCluster = FATX_NO_CLUSTER;
        return Status::Ok;
    }

    nextCluster = value;
    return geometry_.isValidCluster(value) ? Status::Ok : Status::Corrupt;
}

Status FatxTable::allocate(uint32_t previous, uint32_t& cluster)
{
    uint32_t candidate = searchStart_;
    for (uint32_t examined = 0; examined < geometry_.clusterCount; ++examined) {
        if (candidate > geometry_.clusterCount)
            candidate = 1;

        uint32_t value;
        if (const Status status = readEntry(candidate, value); status != Status::Ok)
            return status;

        if (value != ENTRY_FREE) {
            ++candidate;
            continue;
        }

        if (const Status status = writeEntry(candidate, ENTRY_LAST); status != Status::Ok)
            return status;

        if (previous != FATX_NO_CLUSTER) {
            if (const Status status = append(previous, candidate); status != Status::Ok)
                return status;
        }

        cluster = candidate;
        searchStart_ = candidate + 1;

        if (freeClusters_ != UNKNOWN_COUNT)
            --freeClusters_;

        return Status::Ok;
    }

    freeClusters_ = 0;
    return Status::DiskFull;
}

Status FatxTable::append(uint32_t previous, uint32_t cluster)
{
    return writeEntry(previous, cluster);
}

Status FatxTable::release(uint32_t firstCluster)
{
    uint32_t cluster = firstCluster;
    // A chain that loops comes back to an entry that is already free, which next() reports as Corrupt.
    while (cluster != FATX_NO_CLUSTER) {
        uint32_t nextCluster;
        if (const Status status = next(cluster, nextCluster); status != Status::Ok)
            return status;
        if (const Status status = writeEntry(cluster, ENTRY_FREE); status != Status::Ok)
            return status;

        if (freeClusters_ != UNKNOWN_COUNT)
            ++freeClusters_;

        searchStart_ = std::min(searchStart_, cluster);
        cluster = nextCluster;
    }

    return Status::Ok;
}

Status FatxTable::countFree(uint32_t& freeClusters)
{
    if (freeClusters_ == UNKNOWN_COUNT) {
        uint32_t count = 0;
        uint32_t cluster = 1;
        while (cluster <= geometry_.clusterCount) {
            if (const Status status = load(cluster / entriesPerPage_); status != Status::Ok)
                return status;

            const uint32_t pageEnd = std::min((cluster / entriesPerPage_ + 1) * entriesPerPage_,
                                              geometry_.clusterCount + 1);
            for (; cluster < pageEnd; ++cluster) {
                if (entryAt(cluster % entriesPerPage_) != ENTRY_FREE)
                    continue;

                if (count == 0)
                    searchStart_ = cluster; // saves the next search from reading the full part of the drive again

                ++count;
            }
        }

        freeClusters_ = count;
    }

    freeClusters = freeClusters_;
    return Status::Ok;
}
