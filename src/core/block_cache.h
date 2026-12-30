// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/block_device.h"

#include <atomic>
#include <vector>

// A disk seen as a row of bytes, with recently used pieces of it in memory.
//
// NTFS spreads its records over the disk and touches the same few of them again
// and again. Here a change stays in memory until flush(), which sends every
// changed piece once. Neighboring pieces are sent together. Apart from that, the
// order is the one in which they were first changed. What must not reach the disk
// before something else needs a flush() in between. Changes are only sent
// earlier, all of them together, when the place of one is needed.
//
// CachedDevice does the same for FAT and FATX, but only for reading.
class BlockCache {
public:
    static constexpr uint32_t BLOCK_BYTES = 4096;

    // The sectors of the device must not be larger than a block.
    BlockCache(std::shared_ptr<BlockDevice> device, uint32_t blockCount);

    uint64_t size() const { return size_; }

    Status read(uint64_t position, uint32_t count, void* buffer);
    Status write(uint64_t position, uint32_t count, const void* data);

    // For what fills the clusters of a new file. If it is large, it goes straight to
    // the disk, ahead of the changes that are still in memory. takeBack() leaves it
    // there, which does no harm because nothing refers to these clusters then.
    Status writeContents(uint64_t position, uint32_t count, const void* data);

    // Returns once all changes have reached the medium.
    Status flush();

    // Forgets all changes since the last flush(). Returns false, and does nothing,
    // if some of them have been sent already.
    bool takeBack();

    // For what somebody else has written to the device: brings the blocks in memory up to date.
    void update(uint64_t position, uint32_t count, const void* data);

    // Forgets everything, changes included.
    void clear();

    // Ok, or why nothing can be written. For all threads.
    Status checkWritable() const { return writable_; }

    // Forgets all changes that have not been sent and accepts no more of them. A
    // flush that fails does the same: with one half of a change on the disk, any
    // further change could make things worse.
    void refuseWrites(Status reason);

private:
    static constexpr uint64_t UNUSED = UINT64_MAX;

    struct Block {
        uint64_t number = UNUSED; // position on the disk, counted in blocks
        uint64_t lastUse = 0;
        uint64_t firstChange = 0; // since the block was last sent, 0: it is unchanged
        uint32_t changeBegin = 0; // the changed part, in bytes
        uint32_t changeEnd = 0;
        std::unique_ptr<uint8_t[]> data; // empty until the block is used for the first time

        bool isChanged() const { return firstChange != 0; }

        void forget()
        {
            number = UNUSED;
            firstChange = 0;
        }
    };

    using BlockList = std::vector<Block*>;

    Status write(uint64_t position, uint32_t count, const void* data, uint32_t directBytes);
    Status readDirectly(uint64_t position, uint32_t count, uint8_t* buffer);
    Status readFromBlock(uint64_t position, uint32_t count, uint8_t* buffer);
    Status writeDirectly(uint64_t position, uint32_t count, const uint8_t* data);
    Status writeToBlock(uint64_t position, uint32_t count, const uint8_t* data);

    template <typename Action>
    void forEachOverlap(uint64_t position, uint32_t count, Action action);
    Block* find(uint64_t number);
    Status load(uint64_t number, Block*& block);
    Status freeOldest(Block*& block);
    void forgetChanges();
    Status sendChanges();
    Status sendNeighbors(const BlockList& blocks);

    std::shared_ptr<BlockDevice> device_;
    uint64_t size_;
    uint32_t sectorSize_;
    std::atomic<Status> writable_;

    std::vector<Block> blocks_;
    std::vector<uint8_t> transfer_; // joins neighboring blocks into one request
    uint64_t clock_ = 0;            // ticks with every use, which puts the uses in order

    uint64_t runEnd_ = 0;           // number of the block behind the last ones that were loaded
    uint32_t runLength_ = 0;        // how many blocks in a row were loaded until there
    bool isRunWanted_ = false;      // whether even the last of them was asked for

    bool hasSentChanges_ = false;   // since the last flush(), or has tried to
    bool needsFlush_ = false;       // the device has something that may not be on the medium yet
};
