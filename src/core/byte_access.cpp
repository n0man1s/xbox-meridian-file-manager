// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/byte_access.h"

#include <algorithm>
#include <cstring>

Status readBytes(BlockDevice& device, uint64_t offset, void* buffer, uint32_t size)
{
    const uint32_t sectorSize = device.sectorSize();
    auto* target = static_cast<uint8_t*>(buffer);
    while (size > 0) {
        const uint64_t sector = offset / sectorSize;
        const uint32_t skipped = uint32_t(offset % sectorSize);
        uint32_t moved;
        if (skipped == 0 && size >= sectorSize) {
            const uint32_t sectors = size / sectorSize;
            moved = sectors * sectorSize;

            if (const Status status = device.read(sector, sectors, target); status != Status::Ok)
                return status;
        } else {
            uint8_t partial[BlockDevice::MAX_SECTOR_SIZE];
            moved = std::min(size, sectorSize - skipped);

            if (const Status status = device.read(sector, 1, partial); status != Status::Ok)
                return status;

            std::memcpy(target, partial + skipped, moved);
        }

        target += moved;
        offset += moved;
        size -= moved;
    }

    return Status::Ok;
}

Status writeBytes(BlockDevice& device, uint64_t offset, const void* buffer, uint32_t size)
{
    const uint32_t sectorSize = device.sectorSize();
    const auto* source = static_cast<const uint8_t*>(buffer);
    while (size > 0) {
        const uint64_t sector = offset / sectorSize;
        const uint32_t skipped = uint32_t(offset % sectorSize);
        uint32_t moved;
        if (skipped == 0 && size >= sectorSize) {
            const uint32_t sectors = size / sectorSize;
            moved = sectors * sectorSize;

            if (const Status status = device.write(sector, sectors, source); status != Status::Ok)
                return status;
        } else {
            uint8_t partial[BlockDevice::MAX_SECTOR_SIZE];
            moved = std::min(size, sectorSize - skipped);

            if (const Status status = device.read(sector, 1, partial); status != Status::Ok)
                return status;

            std::memcpy(partial + skipped, source, moved);
            if (const Status status = device.write(sector, 1, partial); status != Status::Ok)
                return status;
        }

        source += moved;
        offset += moved;
        size -= moved;
    }

    return Status::Ok;
}

Status appendBytes(BlockDevice& device, uint64_t offset, const void* buffer, uint32_t size)
{
    const uint64_t end = offset + size;
    const uint32_t lastBytes = uint32_t(end % device.sectorSize()); // in a sector that is not filled
    const bool beginsInLastSector = lastBytes > size;
    if (lastBytes == 0 || beginsInLastSector) // then the sector has an earlier part of the file, which is kept
        return writeBytes(device, offset, buffer, size);

    if (const Status status = writeBytes(device, offset, buffer, size - lastBytes); status != Status::Ok)
        return status;

    uint8_t lastSector[BlockDevice::MAX_SECTOR_SIZE] = {};
    std::memcpy(lastSector, static_cast<const uint8_t*>(buffer) + size - lastBytes, lastBytes);
    return device.write(end / device.sectorSize(), 1, lastSector);
}
