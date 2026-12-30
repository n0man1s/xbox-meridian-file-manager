// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/byte_order.h"
#include "core/status.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

struct ScsiCommand {
    enum class Direction : uint8_t { None, FromDevice, ToDevice };

    uint8_t bytes[16] = {};
    uint8_t length = 6;
    Direction direction = Direction::None;
    void* data = nullptr;
    uint32_t dataLength = 0;
};

// Stands in for the USB stack: a card reader with one slot, whose card is a piece of memory.
// Tests can swap the card and let commands fail.
class UsbTransport {
public:
    static constexpr uint32_t MAX_TRANSFER_BYTES = 64 * 1024;
    static constexpr uint32_t SECTOR_BYTES = 512;

    static constexpr uint8_t TEST_UNIT_READY = 0x00;
    static constexpr uint8_t REQUEST_SENSE = 0x03;
    static constexpr uint8_t INQUIRY = 0x12;
    static constexpr uint8_t MODE_SENSE = 0x1A;
    static constexpr uint8_t READ_CAPACITY = 0x25;
    static constexpr uint8_t READ = 0x28;
    static constexpr uint8_t WRITE = 0x2A;

    enum class Result : uint8_t { Passed, Rejected, LinkError, Disconnected };
    using Card = std::vector<uint8_t>;

    struct Error {
        Result result;
        uint8_t senseKey = 0; // these two explain Result::Rejected
        uint8_t senseCode = 0;
        bool isExecuted = false; // true: the drive has done its work nevertheless
    };

    static std::vector<std::shared_ptr<UsbTransport>> attachedDevices() { return attached_; }

    static std::vector<uint32_t> attachedIds()
    {
        std::vector<uint32_t> ids;
        for (const auto& device : attached_)
            ids.push_back(device->id());

        return ids;
    }

    static uint32_t attachmentRevision() { return revision_; }

    uint32_t id() const { return id_; }
    bool isAttached() const { return isAttached_; }
    uint8_t unitCount() { return 1; }

    Result execute(uint8_t, const ScsiCommand& command, uint32_t& transferred)
    {
        transferred = 0;
        const uint8_t operation = command.bytes[0];
        const uint32_t sector = operation == READ || operation == WRITE ? readBigEndian32(&command.bytes[2]) : 0;

        std::optional<Error> error;
        if (isAttached_ && onCommand && operation != REQUEST_SENSE)
            error = onCommand(operation, sector);

        if (!isAttached_)
            return Result::Disconnected;
        if (error && !error->isExecuted)
            return fail(*error);

        const Result result = perform(operation, sector, static_cast<uint8_t*>(command.data), command.dataLength);
        transferred = result == Result::Passed ? command.dataLength : 0;
        return error ? fail(*error) : result;
    }

    // ---- For tests ----

    static std::shared_ptr<UsbTransport> plug(std::shared_ptr<Card> card)
    {
        auto device = std::make_shared<UsbTransport>();
        device->card = std::move(card);
        device->id_ = ++revision_;
        attached_.push_back(device);
        return device;
    }

    void unplug()
    {
        isAttached_ = false;
        attached_.erase(std::remove_if(attached_.begin(), attached_.end(),
                                       [this](const auto& device) { return device.get() == this; }),
                        attached_.end());
        ++revision_;
    }

    std::shared_ptr<Card> card; // null while the slot is empty

    // Is called before each command, and returns the error that it runs into.
    std::function<std::optional<Error>(uint8_t operation, uint32_t sector)> onCommand;

private:
    Result fail(const Error& error)
    {
        senseKey_ = error.senseKey;
        senseCode_ = error.senseCode;
        return error.result;
    }

    Result perform(uint8_t operation, uint32_t sector, uint8_t* data, uint32_t length)
    {
        if (operation == REQUEST_SENSE) {
            std::memset(data, 0, length);
            data[2] = senseKey_;
            data[12] = senseCode_;
            return Result::Passed;
        }

        if (operation == INQUIRY) {
            std::memset(data, 0, length);
            std::memcpy(data + 8, "Generic Card Reader     ", 24);
            return Result::Passed;
        }

        if (!card)
            return fail({Result::Rejected, 0x02, 0x3A});

        const size_t position = size_t(sector) * SECTOR_BYTES;
        switch (operation) {
        case TEST_UNIT_READY: return Result::Passed;
        case MODE_SENSE:      std::memset(data, 0, length); return Result::Passed;
        case READ_CAPACITY:
            writeBigEndian32(data, uint32_t(card->size() / SECTOR_BYTES - 1));
            writeBigEndian32(data + 4, SECTOR_BYTES);
            return Result::Passed;
        case READ:  std::memcpy(data, card->data() + position, length); return Result::Passed;
        case WRITE: std::memcpy(card->data() + position, data, length); return Result::Passed;
        }

        // Does not know this command, like many flash drives with "synchronize cache".
        return fail({Result::Rejected, 0x05, 0x20});
    }

    static inline std::vector<std::shared_ptr<UsbTransport>> attached_;
    static inline uint32_t revision_ = 0;

    uint32_t id_ = 0;
    bool isAttached_ = true;
    uint8_t senseKey_ = 0;
    uint8_t senseCode_ = 0;
};
