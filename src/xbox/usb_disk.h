// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/block_device.h"
#include "xbox/usb_transport.h"

#include <string>
#include <vector>

// One disk behind a USB mass storage device, accessed with SCSI commands.
class UsbDisk final : public BlockDevice {
public:
    // Fails with NotFound while a card slot is empty, and with NotReady while the drive is starting.
    static Status open(std::shared_ptr<UsbTransport> transport, uint8_t unit, std::shared_ptr<UsbDisk>& disk);

    const std::string& productName() const { return productName_; }

    uint32_t sectorSize() const override { return sectorSize_; }
    uint64_t sectorCount() const override { return sectorCount_; }
    bool isWritable() const override { return isWritable_; }
    Status read(uint64_t sector, uint32_t count, void* buffer) override;
    Status write(uint64_t sector, uint32_t count, const void* buffer) override;
    Status flush() override;

    // Remembers what is in these sectors, to recognize the medium by them. Best are those that are
    // different on every medium, such as the first one of a file system. Skips those that cannot be read.
    void rememberSectors(const std::vector<uint64_t>& sectors);

    // Cheap check of the drive: DeviceRemoved if the medium is not the one that was
    // opened, IoError if the drive does not respond anymore.
    Status checkPresence();

    // The same, but compares the medium instead of relying on what the drive says. For use before it is erased.
    Status checkIdentity();

private:
    UsbDisk(std::shared_ptr<UsbTransport> transport, uint8_t unit) : transport_(std::move(transport)), unit_(unit) {}

    // What the drive has to say about a rejected command.
    struct Sense {
        uint8_t key = 0;
        uint8_t code = 0;

        // Whether there is another medium by now, or none.
        bool isMediumGone() const;
    };

    Status checkReady();
    Status identify();
    Status readCapacity(uint32_t& sectorSize, uint64_t& sectorCount);
    UsbTransport::Result resolveDoubt(Sense& sense);
    Status compareMedium();
    void readWriteProtection();
    Status moveSectors(uint64_t sector, uint32_t count, uint8_t* buffer, ScsiCommand::Direction direction);

    // Sends a command. `sense` is filled in when the result is Rejected.
    UsbTransport::Result send(const ScsiCommand& command, uint32_t& transferred, Sense& sense);
    Status sendOrExplain(const ScsiCommand& command, uint32_t minimumLength);

    std::shared_ptr<UsbTransport> transport_;
    uint8_t unit_;
    std::string productName_;
    uint32_t sectorSize_ = 0;
    uint64_t sectorCount_ = 0;
    bool isWritable_ = true;

    enum class WriteCache : uint8_t { Unknown, Present, Absent };
    WriteCache writeCache_ = WriteCache::Unknown;

    struct KnownSector {
        uint64_t number;
        // More than one if it is not certain whether a write has reached the medium.
        std::vector<std::vector<uint8_t>> possibleContents;
    };

    std::vector<KnownSector> knownSectors_;

    bool isOpened_ = false;
    bool isResponding_ = true;      // false: the last command was not even rejected
    bool isMediumGone_ = false;     // for good. There may be another one by now.
    bool isMediumDoubtful_ = false; // until it has been compared, nothing else is done with it
    bool isComparing_ = false;
    int failedComparisons_ = 0;     // since the last successful one
};
