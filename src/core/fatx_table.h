// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/block_device.h"

#include <vector>

// Cluster 0 does not exist on FATX, so it doubles as "none".
constexpr uint32_t FATX_NO_CLUSTER = 0;

// The superblock comes first, then the table, which fills whole pages, and then the clusters.
constexpr uint32_t FATX_SUPERBLOCK_BYTES = 4096;
constexpr uint32_t FATX_TABLE_PAGE_BYTES = 4096;

// Where things are on a FATX partition, worked out from its superblock.
struct FatxGeometry {
    uint32_t bytesPerCluster = 0;
    uint32_t clusterCount = 0; // data clusters are numbered 1 to clusterCount
    uint32_t rootCluster = 0;
    uint64_t dataOffset = 0; // byte offset of cluster 1
    bool hasWideEntries = false; // 32-bit instead of 16-bit table entries

    uint64_t offsetOf(uint32_t cluster) const { return dataOffset + uint64_t(cluster - 1) * bytesPerCluster; }
    bool isValidCluster(uint32_t cluster) const { return cluster >= 1 && cluster <= clusterCount; }
    uint32_t bytesPerTableEntry() const { return hasWideEntries ? 4 : 2; }
};

// The file allocation table: one entry per cluster that names the next cluster of the same file.
class FatxTable {
public:
    FatxTable(BlockDevice& device, const FatxGeometry& geometry);

    // Yields FATX_NO_CLUSTER after the last cluster of a chain.
    Status next(uint32_t cluster, uint32_t& nextCluster);

    // Takes a free cluster and appends it to `previous`, or starts a new chain
    // when `previous` is FATX_NO_CLUSTER.
    Status allocate(uint32_t previous, uint32_t& cluster);

    // Makes `cluster` the next one of a chain that ends with `previous`.
    Status append(uint32_t previous, uint32_t cluster);

    // Frees a chain. Accepts FATX_NO_CLUSTER, the chain of an empty file.
    Status release(uint32_t firstCluster);

    // Scans the whole table the first time and keeps count from then on.
    Status countFree(uint32_t& freeClusters);

    // Returns once every change of the table has reached the medium, and everything that was written before.
    Status save();

    // Like save(), but also does the rest if the table has no changes.
    Status flush();

private:
    Status load(uint32_t page);
    Status readEntry(uint32_t cluster, uint32_t& value);
    Status writeEntry(uint32_t cluster, uint32_t value);
    bool isChanged() const { return changeBegin_ < changeEnd_; }

    uint32_t entryAt(uint32_t index) const;
    void setEntryAt(uint32_t index, uint32_t value);

    BlockDevice& device_;
    const FatxGeometry& geometry_;
    uint32_t entriesPerPage_;

    std::vector<uint8_t> page_; // the one page of the table held in memory
    uint32_t loadedPage_;

    // The changed part of the page, in bytes. Empty once it is certain that it is on the medium.
    uint32_t changeBegin_ = FATX_TABLE_PAGE_BYTES;
    uint32_t changeEnd_ = 0;

    uint32_t searchStart_ = 1; // where the next free cluster is likely to be
    uint32_t freeClusters_;
};
