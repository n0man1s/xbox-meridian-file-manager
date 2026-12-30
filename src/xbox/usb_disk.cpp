// SPDX-License-Identifier: GPL-3.0-or-later
#include "xbox/usb_disk.h"

#include "core/arithmetic.h"
#include "core/byte_order.h"

#include <algorithm>

namespace {

using Direction = ScsiCommand::Direction;
using Result = UsbTransport::Result;

constexpr uint8_t TEST_UNIT_READY = 0x00;
constexpr uint8_t REQUEST_SENSE = 0x03;
constexpr uint8_t INQUIRY = 0x12;
constexpr uint8_t MODE_SENSE_6 = 0x1A;
constexpr uint8_t READ_CAPACITY_10 = 0x25;
constexpr uint8_t READ_10 = 0x28;
constexpr uint8_t WRITE_10 = 0x2A;
constexpr uint8_t SYNCHRONIZE_CACHE_10 = 0x35;
constexpr uint8_t READ_16 = 0x88;
constexpr uint8_t WRITE_16 = 0x8A;
constexpr uint8_t SERVICE_ACTION_IN_16 = 0x9E;
constexpr uint8_t SERVICE_READ_CAPACITY_16 = 0x10;

constexpr uint8_t SENSE_RECOVERED_ERROR = 0x01;
constexpr uint8_t SENSE_NOT_READY = 0x02;
constexpr uint8_t SENSE_ILLEGAL_REQUEST = 0x05;
constexpr uint8_t SENSE_UNIT_ATTENTION = 0x06;
constexpr uint8_t SENSE_DATA_PROTECT = 0x07;
constexpr uint8_t CODE_MEDIUM_CHANGED = 0x28;
constexpr uint8_t CODE_NO_MEDIUM = 0x3A;

constexpr uint8_t TYPE_DISK = 0x00;
constexpr uint8_t TYPE_REDUCED_DISK = 0x0E; // flash drives that call themselves "RBC"

constexpr int COMMAND_ATTEMPTS = 3;
constexpr int COMPARISON_ATTEMPTS = 10;

ScsiCommand makeCommand(uint8_t operation, uint8_t length, Direction direction = Direction::None, void* data = nullptr,
                        uint32_t dataLength = 0)
{
    ScsiCommand command;
    command.bytes[0] = operation;
    command.length = length;
    command.direction = direction;
    command.data = data;
    command.dataLength = dataLength;
    return command;
}

// "SanDisk  Cruzer Blade    " becomes "SanDisk Cruzer Blade".
std::string tidyName(const uint8_t* text, size_t length)
{
    std::string result;
    for (size_t i = 0; i < length; ++i) {
        const char character = text[i] > ' ' && text[i] < 0x7F ? char(text[i]) : ' ';
        if (character != ' ' || (!result.empty() && result.back() != ' '))
            result += character;
    }

    if (!result.empty() && result.back() == ' ')
        result.pop_back();

    return result;
}

} // namespace

// ---- Opening ----------------------------------------------------------------

Status UsbDisk::open(std::shared_ptr<UsbTransport> transport, uint8_t unit, std::shared_ptr<UsbDisk>& disk)
{
    std::shared_ptr<UsbDisk> candidate(new UsbDisk(std::move(transport), unit));
    if (const Status status = candidate->identify(); status != Status::Ok)
        return status;
    if (const Status status = candidate->checkReady(); status != Status::Ok)
        return status;
    if (const Status status = candidate->readCapacity(candidate->sectorSize_, candidate->sectorCount_);
        status != Status::Ok)
        return status;

    candidate->readWriteProtection();

    // The partition table and, if there is none, the start of a file system: that of Linux begins at 1 KB.
    candidate->rememberSectors({0, 1, 2});
    if (!candidate->isResponding_)
        return Status::IoError;

    candidate->isOpened_ = true;
    disk = std::move(candidate);
    return Status::Ok;
}

Status UsbDisk::identify()
{
    uint8_t data[36] = {};
    ScsiCommand command = makeCommand(INQUIRY, 6, Direction::FromDevice, data, sizeof data);
    command.bytes[4] = sizeof data;
    constexpr uint32_t REQUIRED_BYTES = 1; // memory units do not report a name
    if (const Status status = sendOrExplain(command, REQUIRED_BYTES); status != Status::Ok)
        return status;

    const uint8_t type = data[0] & 0x1F;
    if (type != TYPE_DISK && type != TYPE_REDUCED_DISK)
        return Status::Unsupported; // such as the built-in CD-ROM with a drive's own software

    productName_ = tidyName(&data[8], 24);
    return Status::Ok;
}

Status UsbDisk::checkReady()
{
    // Drives report "unit attention" once after being plugged in, and "not ready" while they start.
    Sense sense;
    int attemptsLeft = COMMAND_ATTEMPTS;
    do {
        uint32_t transferred;
        switch (send(makeCommand(TEST_UNIT_READY, 6), transferred, sense)) {
        case Result::Passed:       return Status::Ok;
        case Result::Disconnected: return Status::DeviceRemoved;
        case Result::LinkError:    return Status::IoError;
        case Result::Rejected:     break;
        }
    } while (sense.key == SENSE_UNIT_ATTENTION && --attemptsLeft > 0);

    return sense.key == SENSE_NOT_READY && sense.code == CODE_NO_MEDIUM ? Status::NotFound : Status::NotReady;
}

Status UsbDisk::readCapacity(uint32_t& sectorSize, uint64_t& sectorCount)
{
    uint8_t data[32] = {};
    if (const Status status = sendOrExplain(makeCommand(READ_CAPACITY_10, 10, Direction::FromDevice, data, 8), 8);
        status != Status::Ok)
        return status;

    uint64_t lastSector = readBigEndian32(&data[0]);
    sectorSize = readBigEndian32(&data[4]);

    if (lastSector == UINT32_MAX) { // more than 2 TB
        ScsiCommand command = makeCommand(SERVICE_ACTION_IN_16, 16, Direction::FromDevice, data, sizeof data);
        command.bytes[1] = SERVICE_READ_CAPACITY_16;
        writeBigEndian32(&command.bytes[10], sizeof data);
        if (const Status status = sendOrExplain(command, 12); status != Status::Ok)
            return status;

        lastSector = readBigEndian64(&data[0]);
        sectorSize = readBigEndian32(&data[8]);
    }

    sectorCount = lastSector + 1;
    const bool isUsable = sectorSize >= 512 && sectorSize <= MAX_SECTOR_SIZE && isPowerOfTwo(sectorSize);
    return isUsable ? Status::Ok : Status::Unsupported;
}

void UsbDisk::readWriteProtection()
{
    constexpr uint8_t ALL_PAGES = 0x3F;
    constexpr uint8_t WRITE_PROTECTED = 0x80;

    uint8_t data[192] = {}; // the length that Windows asks for, which is what cheap drives are tested with
    ScsiCommand command = makeCommand(MODE_SENSE_6, 6, Direction::FromDevice, data, sizeof data);
    command.bytes[2] = ALL_PAGES;
    command.bytes[4] = sizeof data;

    // Drives that do not support this have no write protection to report.
    if (sendOrExplain(command, 4) == Status::Ok)
        isWritable_ = !(data[2] & WRITE_PROTECTED);
}

// ---- Recognizing the medium -------------------------------------------------

void UsbDisk::rememberSectors(const std::vector<uint64_t>& sectors)
{
    for (const uint64_t number : sectors) {
        const bool isKnown = std::any_of(knownSectors_.begin(), knownSectors_.end(),
                                         [number](const KnownSector& known) { return known.number == number; });
        if (isKnown)
            continue; // write() has kept it up to date

        std::vector<uint8_t> contents(sectorSize_);
        if (read(number, 1, contents.data()) == Status::Ok)
            knownSectors_.push_back({number, {std::move(contents)}});
        else if (!isResponding_)
            return; // each command takes a minute then
    }
}

// Returns Result::Passed once it is certain that the medium is still the same.
Result UsbDisk::resolveDoubt(Sense& sense)
{
    isComparing_ = true;
    uint32_t transferred;
    Result result = send(makeCommand(TEST_UNIT_READY, 6), transferred, sense);
    if (result == Result::Passed) {
        isMediumDoubtful_ = false; // send() sets it again if anything happens while the medium is compared
        const Status status = compareMedium();

        const bool hasFailed = status != Status::Ok && status != Status::DeviceRemoved;
        failedComparisons_ = hasFailed ? failedComparisons_ + 1 : 0;

        // If one of the sectors has become unreadable, only opening the medium once more puts an end to the doubt.
        isMediumGone_ = status == Status::DeviceRemoved || failedComparisons_ == COMPARISON_ATTEMPTS;
        isMediumDoubtful_ |= hasFailed;

        if (isMediumGone_)
            result = Result::Disconnected;
        else if (isMediumDoubtful_) {
            sense.key = SENSE_NOT_READY;
            result = isResponding_ ? Result::Rejected : Result::LinkError;
        }
    }

    isComparing_ = false;
    return result;
}

// Returns DeviceRemoved if it is not the one that was opened.
Status UsbDisk::compareMedium()
{
    uint32_t sectorSize = 0;
    uint64_t sectorCount = 0;
    const Status answer = readCapacity(sectorSize, sectorCount);
    if (answer != Status::Ok && answer != Status::Unsupported)
        return answer;

    bool isSame = sectorSize == sectorSize_ && sectorCount == sectorCount_ && !knownSectors_.empty();

    std::vector<uint8_t> contents(sectorSize_);
    for (size_t i = 0; i < knownSectors_.size() && isSame; ++i) {
        const KnownSector& known = knownSectors_[i];
        if (const Status status = read(known.number, 1, contents.data()); status != Status::Ok)
            return status;

        isSame = std::count(known.possibleContents.begin(), known.possibleContents.end(), contents) > 0;
    }

    return isSame ? Status::Ok : Status::DeviceRemoved;
}

Status UsbDisk::checkIdentity()
{
    if (knownSectors_.empty())
        return Status::IoError; // none of them could be read

    isMediumDoubtful_ = true;
    for (int attempt = 0; attempt < COMMAND_ATTEMPTS && isMediumDoubtful_; ++attempt) {
        if (const Status presence = checkPresence(); presence != Status::Ok)
            return presence;
    }

    return isMediumDoubtful_ ? Status::IoError : Status::Ok;
}

Status UsbDisk::checkPresence()
{
    uint32_t transferred;
    Sense sense;
    switch (send(makeCommand(TEST_UNIT_READY, 6), transferred, sense)) {
    case Result::Disconnected: return Status::DeviceRemoved;
    case Result::LinkError:    return Status::IoError;
    case Result::Rejected:     return sense.isMediumGone() ? Status::DeviceRemoved : Status::Ok;
    case Result::Passed:       break;
    }

    return Status::Ok;
}

// ---- Reading and writing ----------------------------------------------------

Status UsbDisk::read(uint64_t sector, uint32_t count, void* buffer)
{
    return moveSectors(sector, count, static_cast<uint8_t*>(buffer), Direction::FromDevice);
}

Status UsbDisk::write(uint64_t sector, uint32_t count, const void* buffer)
{
    auto* const bytes = static_cast<uint8_t*>(const_cast<void*>(buffer));

    // Between the start of the command and its confirmation, both the old and the new contents are possible.
    std::vector<KnownSector*> changing;
    for (KnownSector& known : knownSectors_) {
        if (known.number >= sector && known.number - sector < count) {
            const uint8_t* const contents = bytes + size_t(known.number - sector) * sectorSize_;
            known.possibleContents.emplace_back(contents, contents + sectorSize_);
            changing.push_back(&known);
        }
    }

    const Status status = moveSectors(sector, count, bytes, Direction::ToDevice);
    if (status == Status::Ok) {
        for (KnownSector* known : changing)
            known->possibleContents = {known->possibleContents.back()};
    }

    return status;
}

Status UsbDisk::moveSectors(uint64_t sector, uint32_t count, uint8_t* buffer, Direction direction)
{
    const bool isRead = direction == Direction::FromDevice;
    const uint32_t maxSectors = UsbTransport::MAX_TRANSFER_BYTES / sectorSize_;
    while (count > 0) {
        const uint32_t sectors = std::min(count, maxSectors);
        const uint32_t bytes = sectors * sectorSize_;

        ScsiCommand command;
        if (sector + sectors <= UINT32_MAX) {
            command = makeCommand(isRead ? READ_10 : WRITE_10, 10, direction, buffer, bytes);
            writeBigEndian32(&command.bytes[2], uint32_t(sector));
            command.bytes[7] = uint8_t(sectors >> 8);
            command.bytes[8] = uint8_t(sectors);
        } else {
            command = makeCommand(isRead ? READ_16 : WRITE_16, 16, direction, buffer, bytes);
            writeBigEndian32(&command.bytes[2], uint32_t(sector >> 32));
            writeBigEndian32(&command.bytes[6], uint32_t(sector));
            writeBigEndian32(&command.bytes[10], sectors);
        }

        if (const Status status = sendOrExplain(command, bytes); status != Status::Ok)
            return status;

        sector += sectors;
        count -= sectors;
        buffer += bytes;
    }

    return Status::Ok;
}

Status UsbDisk::flush()
{
    if (writeCache_ == WriteCache::Absent)
        return Status::Ok;

    uint32_t transferred;
    Sense sense;
    const Result result = send(makeCommand(SYNCHRONIZE_CACHE_10, 10), transferred, sense);
    if (result == Result::Disconnected)
        return Status::DeviceRemoved;

    if (result == Result::Passed) {
        writeCache_ = WriteCache::Present;
        return Status::Ok;
    }

    // Most flash drives write straight through and reject the command. Some get
    // confused by it. Either way there is no point in sending it again.
    const bool isConfused = result == Result::LinkError && writeCache_ == WriteCache::Unknown;
    if (!isConfused && sense.key != SENSE_ILLEGAL_REQUEST)
        return Status::IoError;

    writeCache_ = WriteCache::Absent;
    return Status::Ok;
}

// ---- Sending commands -------------------------------------------------------

bool UsbDisk::Sense::isMediumGone() const
{
    const bool isAttention = key == SENSE_UNIT_ATTENTION;
    return (code == CODE_NO_MEDIUM && (key == SENSE_NOT_READY || isAttention))
        || (code == CODE_MEDIUM_CHANGED && isAttention);
}

UsbTransport::Result UsbDisk::send(const ScsiCommand& command, uint32_t& transferred, Sense& sense)
{
    transferred = 0;

    if (isMediumGone_)
        return Result::Disconnected;

    if (isMediumDoubtful_ && !isComparing_) {
        if (const Result result = resolveDoubt(sense); result != Result::Passed)
            return result;
    }

    const Result result = transport_->execute(unit_, command, transferred);
    isResponding_ = result != Result::LinkError;

    if (result != Result::Rejected)
        return result;

    uint8_t data[18] = {};
    ScsiCommand request = makeCommand(REQUEST_SENSE, 6, Direction::FromDevice, data, sizeof data);
    request.bytes[4] = sizeof data;

    uint32_t senseLength;
    const Result senseResult = transport_->execute(unit_, request, senseLength);
    if (senseResult == Result::Disconnected || senseResult == Result::LinkError)
        return senseResult;

    sense.key = data[2] & 0x0F;
    sense.code = data[12];

    // While the disk is being opened, this is about the medium that is wanted.
    if (isOpened_) {
        isMediumGone_ |= sense.isMediumGone();

        // Drives report "unit attention" only once, and not all of them give the right reason
        // for it. So any reason may mean that the medium has been replaced.
        isMediumDoubtful_ |= sense.key == SENSE_UNIT_ATTENTION;
    }

    return isMediumGone_ ? Result::Disconnected : Result::Rejected;
}

Status UsbDisk::sendOrExplain(const ScsiCommand& command, uint32_t minimumLength)
{
    for (int attempt = 0; attempt < COMMAND_ATTEMPTS; ++attempt) {
        uint32_t transferred;
        Sense sense;
        const Result result = send(command, transferred, sense);
        if (result == Result::Disconnected)
            return Status::DeviceRemoved;
        if (result == Result::LinkError)
            return Status::IoError;
        if (result == Result::Passed || sense.key <= SENSE_RECOVERED_ERROR)
            return transferred >= minimumLength ? Status::Ok : Status::IoError;

        if (sense.isMediumGone())
            return Status::DeviceRemoved;
        if (sense.key == SENSE_DATA_PROTECT)
            return Status::ReadOnly;
        if (sense.key == SENSE_ILLEGAL_REQUEST)
            return Status::Unsupported;

        // Anything else may be a one-time event, such as the notice after a reset.
    }

    return Status::IoError;
}
