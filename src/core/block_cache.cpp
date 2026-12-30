// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/block_cache.h"

#include "core/arithmetic.h"

#include <algorithm>
#include <cstring>
#include <new>

namespace {

constexpr uint32_t MAX_JOINED_BLOCKS = 16;         // 64 KB, the most that one USB command moves
constexpr uint32_t DIRECT_WRITE_BYTES = 32 * 1024; // worth a request of its own
constexpr uint32_t NEVER_DIRECT = UINT32_MAX;

} // namespace

BlockCache::BlockCache(std::shared_ptr<BlockDevice> device, uint32_t blockCount)
    : device_(std::move(device)),
      size_(device_->sectorCount() * device_->sectorSize()),
      sectorSize_(device_->sectorSize()),
      writable_(device_->isWritable() ? Status::Ok : Status::ReadOnly),
      blocks_(blockCount),
      transfer_(MAX_JOINED_BLOCKS * BLOCK_BYTES)
{}

Status BlockCache::read(uint64_t position, uint32_t count, void* buffer)
{
    if (position > size_ || count > size_ - position)
        return Status::Corrupt; // the file system points past the end of the disk

    auto* target = static_cast<uint8_t*>(buffer);

    // This is mostly part of a file. Tables and folders are read in smaller pieces, which are worth remembering.
    if (count > BLOCK_BYTES && position % sectorSize_ == 0)
        return readDirectly(position, count, target);

    while (count > 0) {
        const uint32_t part = std::min(count, BLOCK_BYTES - uint32_t(position % BLOCK_BYTES));
        if (const Status status = readFromBlock(position, part, target); status != Status::Ok)
            return status;

        position += part;
        target += part;
        count -= part;
    }

    return Status::Ok;
}

Status BlockCache::write(uint64_t position, uint32_t count, const void* data)
{
    return write(position, count, data, NEVER_DIRECT);
}

Status BlockCache::writeContents(uint64_t position, uint32_t count, const void* data)
{
    return write(position, count, data, DIRECT_WRITE_BYTES);
}

Status BlockCache::write(uint64_t position, uint32_t count, const void* data, uint32_t directBytes)
{
    if (writable_ != Status::Ok)
        return writable_;
    if (position > size_ || count > size_ - position)
        return Status::Corrupt;

    const auto* source = static_cast<const uint8_t*>(data);
    while (count > 0) {
        const uint32_t offset = uint32_t(position % BLOCK_BYTES);
        const bool isDirect = offset == 0 && count >= directBytes;
        const uint32_t part = isDirect ? count - count % BLOCK_BYTES : std::min(count, BLOCK_BYTES - offset);

        const Status status = isDirect ? writeDirectly(position, part, source) : writeToBlock(position, part, source);
        if (status != Status::Ok)
            return status;

        position += part;
        source += part;
        count -= part;
    }

    return Status::Ok;
}

Status BlockCache::flush()
{
    if (writable_ != Status::Ok)
        return writable_;
    if (const Status status = sendChanges(); status != Status::Ok)
        return status;

    if (needsFlush_) {
        if (const Status status = device_->flush(); status != Status::Ok) {
            refuseWrites(status);
            return status;
        }
    }

    needsFlush_ = false;
    hasSentChanges_ = false;
    return Status::Ok;
}

bool BlockCache::takeBack()
{
    if (hasSentChanges_)
        return false;

    forgetChanges();
    return true;
}

void BlockCache::update(uint64_t position, uint32_t count, const void* data)
{
    forEachOverlap(position, count, [data](Block& block, uint32_t offset, uint32_t done, uint32_t bytes) {
        std::memcpy(block.data.get() + offset, static_cast<const uint8_t*>(data) + done, bytes);
    });
}

void BlockCache::clear()
{
    for (Block& block : blocks_)
        block.forget();
}

void BlockCache::refuseWrites(Status reason)
{
    writable_.store(reason);
    forgetChanges();
}

// ---- Large requests ---------------------------------------------------------

Status BlockCache::readDirectly(uint64_t position, uint32_t count, uint8_t* buffer)
{
    // Most files end within a sector, but `buffer` may have no room for the rest of it. Then the last piece
    // takes a detour, because copying it in memory is much faster than another request for that sector.
    const uint32_t detour = count % sectorSize_ == 0 ? 0 : count % uint32_t(transfer_.size());
    const uint32_t direct = count - detour;
    if (direct > 0) {
        if (const Status status = device_->read(position / sectorSize_, direct / sectorSize_, buffer);
            status != Status::Ok)
            return status;
    }

    if (detour > 0) {
        const uint32_t sectors = uint32_t(roundUp(detour, sectorSize_)) / sectorSize_;
        const Status status = device_->read((position + direct) / sectorSize_, sectors, transfer_.data());
        if (status != Status::Ok)
            return status;

        std::memcpy(buffer + direct, transfer_.data(), detour);
    }

    forEachOverlap(position, count, [buffer](const Block& block, uint32_t offset, uint32_t done, uint32_t bytes) {
        if (block.isChanged())
            std::memcpy(buffer + done, block.data.get() + offset, bytes);
    });

    return Status::Ok;
}

Status BlockCache::writeDirectly(uint64_t position, uint32_t count, const uint8_t* data)
{
    const uint64_t first = position / BLOCK_BYTES;
    const uint64_t end = first + count / BLOCK_BYTES;
    for (Block& block : blocks_) {
        if (block.number >= first && block.number < end)
            block.forget();
    }

    needsFlush_ = true;
    return device_->write(position / sectorSize_, count / sectorSize_, data);
}

// ---- Small requests ---------------------------------------------------------

Status BlockCache::readFromBlock(uint64_t position, uint32_t count, uint8_t* buffer)
{
    Block* block = nullptr;
    if (const Status status = load(position / BLOCK_BYTES, block); status != Status::Ok)
        return status;

    std::memcpy(buffer, block->data.get() + position % BLOCK_BYTES, count);
    return Status::Ok;
}

Status BlockCache::writeToBlock(uint64_t position, uint32_t count, const uint8_t* data)
{
    const uint64_t number = position / BLOCK_BYTES;
    uint32_t offset = uint32_t(position % BLOCK_BYTES);
    Block* block = find(number);
    if (!block && count == BLOCK_BYTES) {
        // What is replaced as a whole does not have to be read before.
        if (const Status status = freeOldest(block); status != Status::Ok)
            return status;

        block->number = number;
    } else {
        if (!block) {
            if (const Status status = load(number, block); status != Status::Ok)
                return status;
        }

        // NTFS-3G often rewrites a whole block because of a single bit. Only what really differs is sent.
        const uint8_t* const old = block->data.get() + offset;
        const uint32_t same = uint32_t(std::mismatch(data, data + count, old).first - data);
        if (same == count)
            return Status::Ok;

        while (data[count - 1] == old[count - 1])
            --count;

        offset += same;
        data += same;
        count -= same;
    }

    std::memcpy(block->data.get() + offset, data, count);

    const uint32_t end = offset + count;
    if (block->isChanged()) {
        block->changeBegin = std::min(block->changeBegin, offset);
        block->changeEnd = std::max(block->changeEnd, end);
    } else {
        block->firstChange = ++clock_;
        block->changeBegin = offset;
        block->changeEnd = end;
    }

    return Status::Ok;
}

// ---- Blocks -----------------------------------------------------------------

// Calls `action` for every block in memory that has some of these bytes: with the block, the place
// in it, the place in the request, and the number of bytes.
template <typename Action>
void BlockCache::forEachOverlap(uint64_t position, uint32_t count, Action action)
{
    const uint64_t end = position + count;
    for (Block& block : blocks_) {
        const uint64_t blockStart = block.number * BLOCK_BYTES;
        if (block.number == UNUSED || blockStart >= end || blockStart + BLOCK_BYTES <= position)
            continue;

        const uint64_t from = std::max(blockStart, position);
        const uint64_t to = std::min(blockStart + BLOCK_BYTES, end);
        action(block, uint32_t(from - blockStart), uint32_t(from - position), uint32_t(to - from));
    }
}

BlockCache::Block* BlockCache::find(uint64_t number)
{
    const auto found = std::find_if(blocks_.begin(), blocks_.end(),
                                    [number](const Block& block) { return block.number == number; });
    if (found == blocks_.end())
        return nullptr;

    found->lastUse = ++clock_;
    return &*found;
}

// Gets a block from memory or from the disk. After a run of blocks that were all asked for, as many again are
// fetched at once: 1, 1, 2, 4 and so on. Such a run through the cluster of a folder ends exactly with it. What is
// behind it rarely belongs to the same folder.
Status BlockCache::load(uint64_t number, Block*& block)
{
    isRunWanted_ |= (number + 1 == runEnd_);

    block = find(number);
    if (block)
        return Status::Ok;

    if (number != runEnd_ || !isRunWanted_)
        runLength_ = 0;

    const uint32_t blocksToLoad = std::clamp(runLength_, 1u, MAX_JOINED_BLOCKS);
    const uint64_t start = number * BLOCK_BYTES;
    BlockList loaded;
    do {
        if (const Status status = freeOldest(loaded.emplace_back()); status != Status::Ok)
            return status;
    } while (loaded.size() < blocksToLoad && start + loaded.size() * BLOCK_BYTES < size_
             && !find(number + loaded.size()));

    const auto read = [&] {
        const uint32_t bytes = uint32_t(std::min<uint64_t>(loaded.size() * BLOCK_BYTES, size_ - start));
        return device_->read(start / sectorSize_, bytes / sectorSize_, transfer_.data());
    };

    Status status = read();
    if (status == Status::IoError && loaded.size() > 1) {
        loaded.resize(1); // maybe the defect is only in the others
        runLength_ = 0;
        status = read();
    }

    if (status != Status::Ok)
        return status;

    for (size_t i = 0; i < loaded.size(); ++i) {
        std::memcpy(loaded[i]->data.get(), transfer_.data() + i * BLOCK_BYTES, BLOCK_BYTES);
        loaded[i]->number = number + i;
    }

    runEnd_ = number + loaded.size();
    runLength_ += uint32_t(loaded.size());
    isRunWanted_ = loaded.size() == 1;

    block = loaded.front();
    return Status::Ok;
}

// Empties the block that was not used for the longest time. If it has a change, all changes are sent first.
Status BlockCache::freeOldest(Block*& block)
{
    block = &*std::min_element(blocks_.begin(), blocks_.end(),
                               [](const Block& a, const Block& b) { return a.lastUse < b.lastUse; });
    if (block->isChanged()) {
        if (const Status status = sendChanges(); status != Status::Ok)
            return status;
    }

    if (!block->data) {
        block->data.reset(new (std::nothrow) uint8_t[BLOCK_BYTES]);
        if (!block->data)
            return Status::OutOfMemory;
    }

    block->number = UNUSED;
    block->lastUse = ++clock_;
    return Status::Ok;
}

void BlockCache::forgetChanges()
{
    for (Block& block : blocks_) {
        if (block.isChanged())
            block.forget();
    }
}

// Up to 64 KB of blocks that follow each other on the disk are sent together, even if they were changed
// at different times. A record that lies across two blocks is then rarely cut in half when the drive is
// pulled out.
Status BlockCache::sendChanges()
{
    BlockList changed;
    for (Block& block : blocks_) {
        if (block.isChanged())
            changed.push_back(&block);
    }

    std::sort(changed.begin(), changed.end(), [](const Block* a, const Block* b) { return a->number < b->number; });

    std::vector<BlockList> groups;
    for (Block* block : changed) {
        const bool isNeighbor = !groups.empty() && groups.back().back()->number + 1 == block->number;
        if (!isNeighbor || groups.back().size() == MAX_JOINED_BLOCKS)
            groups.emplace_back();

        groups.back().push_back(block);
    }

    const auto firstChange = [](const BlockList& group) {
        const auto isEarlier = [](const Block* a, const Block* b) { return a->firstChange < b->firstChange; };
        return (*std::min_element(group.begin(), group.end(), isEarlier))->firstChange;
    };

    std::sort(groups.begin(), groups.end(),
              [&](const BlockList& a, const BlockList& b) { return firstChange(a) < firstChange(b); });

    for (const BlockList& group : groups) {
        if (const Status status = sendNeighbors(group); status != Status::Ok) {
            refuseWrites(status);
            return status;
        }
    }

    for (Block* block : changed)
        block->firstChange = 0;

    return Status::Ok;
}

// Writes blocks that follow each other on the disk with a single request.
Status BlockCache::sendNeighbors(const BlockList& blocks)
{
    uint32_t bytes = 0;
    for (const Block* block : blocks) {
        std::memcpy(transfer_.data() + bytes, block->data.get(), BLOCK_BYTES);
        bytes += BLOCK_BYTES;
    }

    needsFlush_ = true;
    hasSentChanges_ = true;

    const uint32_t firstSector = blocks.front()->changeBegin / sectorSize_;
    const uint32_t lastSector = (bytes - BLOCK_BYTES + blocks.back()->changeEnd - 1) / sectorSize_;
    return device_->write(blocks.front()->number * BLOCK_BYTES / sectorSize_ + firstSector,
                          lastSector - firstSector + 1, transfer_.data() + firstSector * sectorSize_);
}
