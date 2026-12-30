// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests how the app keeps track of drives, with the real code for the Xbox, and a simulated hard drive and card reader
// (see simulated_xbox/). A card may be swapped at any time, and nothing may ever be written to the wrong one.

#include "xbox/drive_manager.h"

#include "check.h"
#include "core/byte_order.h"
#include "ram_disk.h"
#include "xbox/kernel_volume.h"

#include <windows.h>

#include <atomic>
#include <future>
#include <map>

using Card = UsbTransport::Card;
using Result = UsbTransport::Result;
using Error = UsbTransport::Error;
using MaybeError = std::optional<Error>; // none: the command works

DWORD GetTickCount()
{
    static std::atomic<DWORD> milliseconds{0};
    return milliseconds += 10;
}

namespace {

constexpr size_t CARD_BYTES = 40 << 20;

constexpr uint8_t NOT_READY = 0x02;
constexpr uint8_t MEDIUM_ERROR = 0x03;
constexpr uint8_t UNIT_ATTENTION = 0x06;

constexpr uint8_t BECOMING_READY = 0x04; // these belong to the sense keys above
constexpr uint8_t UNREADABLE = 0x11;
constexpr uint8_t MEDIUM_CHANGED = 0x28;
constexpr uint8_t WAS_RESET = 0x29;

constexpr Error LINK_ERROR = {Result::LinkError};
constexpr Error STARTING = {Result::Rejected, NOT_READY, BECOMING_READY};
constexpr Error RESET = {Result::Rejected, UNIT_ATTENTION, WAS_RESET};

struct SilentListener : ProgressListener {
    void onProgress(const Progress&) override {}
    bool isCancelRequested() override { return false; }
};

Status format(DriveManager& manager, const Drive& drive, const std::string& label = "NEW")
{
    SilentListener listener;
    return manager.formatDisk(drive, {DiskFormat::Fat32, label}, listener);
}

Drive onlyDrive(const DriveManager& manager)
{
    const std::vector<Drive> drives = manager.drives();
    CHECK(drives.size() == 1);
    return drives[0];
}

bool hasFolder(const Drive& drive, const std::string& path)
{
    Entry entry;
    return drive.volume && drive.volume->stat(path, entry) == Status::Ok;
}

std::shared_ptr<Card> makeCard(const std::string& label)
{
    const auto card = std::make_shared<Card>(CARD_BYTES);
    const auto reader = UsbTransport::plug(card);
    DriveManager manager;
    manager.refresh();

    CHECK_OK(format(manager, onlyDrive(manager), label));
    const Drive drive = onlyDrive(manager);
    CHECK_OK(drive.volume->createFolder("/" + label));
    CHECK_OK(drive.volume->settle());
    reader->unplug();

    // The SD Association's formatter and many cameras do not give a card a number in its partition table.
    // Then this sector is the same on all cards of a size.
    std::fill(card->begin() + 440, card->begin() + 446, uint8_t(0));
    return card;
}

std::string labelOf(const std::shared_ptr<Card>& card)
{
    const auto reader = UsbTransport::plug(card);
    DriveManager manager;
    manager.refresh();

    const Drive drive = onlyDrive(manager);
    reader->unplug();
    return drive.volume ? drive.volume->label() : "";
}

// Puts another card into the reader when a certain command comes, which gets `error` for that.
void swapCardAt(int moment, UsbTransport& reader, const std::shared_ptr<Card>& newCard, const MaybeError& error = RESET)
{
    reader.onCommand = [&reader, newCard, error, commandsLeft = moment](uint8_t, uint32_t) mutable -> MaybeError {
        if (commandsLeft-- != 0)
            return {};

        reader.card = newCard;
        return error;
    };
}

void testFormatting()
{
    const auto reader = UsbTransport::plug(makeCard("OLD"));
    DriveManager manager;
    manager.refresh();
    const Drive old = onlyDrive(manager);
    CHECK(old.name == "USB1:" && old.description == "OLD" && hasFolder(old, "/OLD"));

    CHECK_OK(format(manager, old));
    CHECK_STATUS(Status::DeviceRemoved, old.volume->createFolder("/LATE")); // a panel may still show it

    const Drive formatted = onlyDrive(manager);
    CHECK(formatted.name == "USB1:" && formatted.description == "NEW" && formatted.volume);
    CHECK(!hasFolder(formatted, "/OLD") && !hasFolder(formatted, "/LATE"));
    CHECK_OK(format(manager, formatted)); // once more

    CHECK_STATUS(Status::DeviceRemoved, format(manager, Drive())); // such as the Xbox hard drive

    reader->unplug();
    manager.refresh();
    CHECK(manager.drives().empty());
    CHECK_STATUS(Status::DeviceRemoved, format(manager, formatted));
}

// All drives on the disk are replaced by the one that was chosen.
void testSeveralPartitions()
{
    const auto card = std::make_shared<Card>(CARD_BYTES);
    uint8_t* const table = card->data() + 446;
    for (int i = 0; i < 2; ++i) {
        table[16 * i + 4] = 0x0C;
        writeLittleEndian(&table[16 * i + 8], uint32_t(2048 + 40000 * i));
        writeLittleEndian(&table[16 * i + 12], uint32_t(40000));
    }

    writeLittleEndian(card->data() + 510, uint16_t(0xAA55));

    const auto reader = UsbTransport::plug(card);
    DriveManager manager;
    manager.refresh();
    const std::vector<Drive> drives = manager.drives();
    CHECK(drives.size() == 2 && drives[0].name == "USB1:" && drives[1].name == "USB2:");

    CHECK_OK(format(manager, drives[1]));
    CHECK(onlyDrive(manager).name == "USB2:");
    reader->unplug();
}

// The user has confirmed that card A may be erased, but by now, card B is in the reader.
void testSwapBeforeFormatting()
{
    for (const uint8_t reportedCode :
         {MEDIUM_CHANGED, WAS_RESET, uint8_t(0)}) { // cheap readers do not report it at all
        for (const bool isWorkerBusy : {false, true}) {
            const auto cardB = makeCard("B");
            const Card before = *cardB;
            const auto reader = UsbTransport::plug(makeCard("A"));
            DriveManager manager;
            manager.refresh();
            const Drive driveA = onlyDrive(manager);

            CHECK(std::equal(before.begin(), before.begin() + 512, reader->card->begin()));

            reader->card = cardB;
            bool isReported = reportedCode == 0;
            reader->onCommand = [&](uint8_t, uint32_t) -> MaybeError {
                if (isReported)
                    return {};

                isReported = true;
                return Error{Result::Rejected, UNIT_ATTENTION, reportedCode};
            };

            if (isWorkerBusy)
                manager.refreshAll(); // at the end of a job, and before the user could see that a card is new

            CHECK_STATUS(Status::DeviceRemoved, format(manager, driveA));
            CHECK(*cardB == before);

            manager.refresh();
            manager.refresh();
            CHECK(onlyDrive(manager).description == "B" && onlyDrive(manager).disk.id != driveA.disk.id);
            reader->unplug();
        }
    }
}

// Most readers say so while their slot is empty.
void testSwapWhileIdle()
{
    const auto cardB = makeCard("B");
    const Card before = *cardB;
    const auto reader = UsbTransport::plug(makeCard("A"));
    DriveManager manager;
    manager.refresh();
    const Drive driveA = onlyDrive(manager);

    reader->card = nullptr;
    manager.refresh();
    CHECK(manager.drives().empty());

    reader->card = cardB;
    manager.refresh();
    CHECK(onlyDrive(manager).description == "B");

    CHECK_STATUS(Status::DeviceRemoved, format(manager, driveA));
    CHECK_STATUS(Status::DeviceRemoved, driveA.volume->createFolder("/LATE"));
    CHECK(*cardB == before);
    reader->unplug();
}

// Swaps the card while the drives are opened for the first time. Whatever the user sees after that is what is erased.
void testSwapWhileOpening()
{
    const auto cardA = makeCard("A");
    const auto cardB = makeCard("B");
    const Card before = *cardB;
    for (const bool isReported : {true, false}) {
        int moment = 0;
        for (bool hasSwapped = true; hasSwapped; ++moment) {
            const auto reader = UsbTransport::plug(std::make_shared<Card>(*cardA));
            swapCardAt(moment, *reader, cardB, isReported ? RESET : MaybeError());

            DriveManager manager;
            manager.refresh();
            reader->onCommand = nullptr;
            hasSwapped = reader->card == cardB;

            const std::vector<Drive> drives = manager.drives();
            if (!drives.empty() && drives[0].description == "A") {
                CHECK_STATUS(hasSwapped ? Status::DeviceRemoved : Status::Ok, format(manager, drives[0]));
                CHECK(*cardB == before);
            }

            reader->unplug();
        }

        std::printf("swapped the card at %d moments while opening it\n", moment - 1);
    }
}

// Whatever command is the first one that the new card gets.
void testSwapWhileWriting()
{
    const auto cardB = makeCard("B");
    const Card before = *cardB;
    const auto cardA = makeCard("A");
    for (int moment = 0; moment < 12; ++moment) {
        const auto reader = UsbTransport::plug(std::make_shared<Card>(*cardA));
        DriveManager manager;
        manager.refresh();
        const Drive drive = onlyDrive(manager);

        swapCardAt(moment, *reader, cardB);
        for (int i = 0; reader->card != cardB; ++i) {
            Status status = drive.volume->createFolder("/" + std::to_string(i));
            if (status == Status::Ok)
                status = drive.volume->settle();

            CHECK((status == Status::Ok) == (reader->card != cardB));
        }

        CHECK_STATUS(Status::DeviceRemoved, drive.volume->createFolder("/LATE"));
        CHECK(*cardB == before);
        reader->unplug();
    }
}

// Swaps the card at one moment after the other, counted in commands, until formatting is over before that.
void testSwapWhileFormatting(const std::shared_ptr<Card>& cardA)
{
    const auto cardB = makeCard("B");
    const Card before = *cardB;
    int moment = 0;
    for (bool hasSwapped = true; hasSwapped; ++moment) {
        const auto erasedCard = std::make_shared<Card>(*cardA);
        const auto reader = UsbTransport::plug(erasedCard);
        DriveManager manager;
        manager.refresh();

        swapCardAt(moment, *reader, cardB);
        const Status status = format(manager, onlyDrive(manager));
        hasSwapped = reader->card == cardB;

        CHECK(*cardB == before);
        reader->unplug();

        if (status == Status::Ok) // possible with one of the last commands, which open the new drive
            CHECK(labelOf(erasedCard) == "NEW");
    }

    std::printf("swapped the card at %d moments while formatting\n", moment - 1);
}

// The reader is busy with the new card for a moment. What was known of the old one must not be lost over that.
void testSwapAndRetry()
{
    const auto cardB = makeCard("B");
    const Card before = *cardB;
    for (const Error& second : {STARTING, LINK_ERROR}) {
        for (const bool isReported : {true, false}) {
            const auto reader = UsbTransport::plug(makeCard("A"));
            DriveManager manager;
            manager.refresh();

            bool isReady = true;
            reader->onCommand = [&](uint8_t operation, uint32_t) -> MaybeError {
                if (reader->card != cardB && operation == UsbTransport::WRITE) {
                    reader->card = cardB;
                    isReady = false;

                    if (isReported)
                        return RESET;
                }

                return isReady ? MaybeError() : second;
            };

            CHECK_STATUS(Status::IoError, format(manager, onlyDrive(manager)));
            isReady = true;
            CHECK_STATUS(Status::DeviceRemoved, format(manager, onlyDrive(manager)));
            CHECK(*cardB == before);

            manager.refresh();
            manager.refresh();
            CHECK(onlyDrive(manager).description == "B");
            reader->unplug();
        }
    }
}

// Some drives lose their power for a moment, and have to start again. They are still the same.
void testRestart()
{
    for (const Error& second : {STARTING, LINK_ERROR}) {
        const auto reader = UsbTransport::plug(makeCard("A"));
        DriveManager manager;
        manager.refresh();
        const Drive drive = onlyDrive(manager);

        bool hasRestarted = false;
        bool isReady = true;
        reader->onCommand = [&](uint8_t operation, uint32_t) -> MaybeError {
            if (!hasRestarted && operation == UsbTransport::WRITE) {
                hasRestarted = true;
                isReady = false;
                return RESET;
            }

            return isReady ? MaybeError() : second;
        };

        Status status = drive.volume->createFolder("/X");
        if (status == Status::Ok)
            status = drive.volume->settle();

        CHECK(status != Status::Ok && status != Status::DeviceRemoved);

        if (second.result == Result::Rejected)
            manager.refresh(); // does not take the drive away

        CHECK(onlyDrive(manager).disk.id == drive.disk.id);

        isReady = true;
        CHECK_OK(drive.volume->createFolder("/Y")); // the user chooses "Try again"
        CHECK_OK(drive.volume->settle());
        manager.refresh();
        CHECK(onlyDrive(manager).disk.id == drive.disk.id && hasFolder(drive, "/Y"));
        reader->unplug();
    }
}

// The drive has restarted, and cannot read one of the sectors by which it was recognized, for a moment or for good.
void testUnreadableSector()
{
    for (const int errors : {5, INT32_MAX}) {
        const auto reader = UsbTransport::plug(makeCard("A"));
        DriveManager manager;
        manager.refresh();
        const uint32_t diskId = onlyDrive(manager).disk.id;

        bool hasRestarted = false;
        int errorsLeft = errors;
        reader->onCommand = [&](uint8_t operation, uint32_t sector) -> MaybeError {
            if (!hasRestarted) {
                hasRestarted = true;
                return RESET;
            }

            if (operation == UsbTransport::READ && sector == 2 && errorsLeft-- > 0)
                return Error{Result::Rejected, MEDIUM_ERROR, UNREADABLE};

            return {};
        };

        for (int i = 0; i < 20; ++i)
            manager.refresh();

        CHECK(hasFolder(onlyDrive(manager), "/A"));
        CHECK((onlyDrive(manager).disk.id == diskId) == (errors == 5)); // otherwise, it was opened once more
        CHECK_OK(onlyDrive(manager).volume->createFolder("/X"));
        reader->unplug();
    }
}

// Each command to such a drive takes a minute, so it has to be left alone.
void testDeadDrive()
{
    for (const uint8_t deadOperation : {UsbTransport::INQUIRY, UsbTransport::READ}) {
        const auto reader = UsbTransport::plug(makeCard("A"));
        int errors = 0;
        reader->onCommand = [&](uint8_t operation, uint32_t) -> MaybeError {
            if (operation != deadOperation)
                return {};

            ++errors;
            return LINK_ERROR;
        };

        DriveManager manager;
        for (int i = 0; i < 10; ++i)
            manager.refresh();

        CHECK(errors == 1 && onlyDrive(manager).status == Status::IoError);
        reader->unplug();
    }

    const auto reader = UsbTransport::plug(makeCard("A"));
    DriveManager manager;
    manager.refresh();

    int commands = 0;
    reader->onCommand = [&](uint8_t, uint32_t) -> MaybeError {
        if (++commands == 1)
            return RESET;
        return LINK_ERROR;
    };

    for (int i = 0; i < 10; ++i)
        manager.refresh();

    CHECK(commands == 2);
    CHECK(onlyDrive(manager).status == Status::IoError && !onlyDrive(manager).volume);
    reader->unplug();
}

// A drive that restarts at any moment while it is formatted: with or without having done its last command.
void testRestartWhileFormatting()
{
    int writeCount = INT32_MAX;
    for (int moment = 1; moment <= writeCount; ++moment) {
        for (const bool isExecuted : {false, true}) {
            const auto reader = UsbTransport::plug(std::make_shared<Card>(CARD_BYTES));
            DriveManager manager;
            manager.refresh();

            int writes = 0;
            reader->onCommand = [&](uint8_t operation, uint32_t) -> MaybeError {
                if (operation != UsbTransport::WRITE || ++writes != moment)
                    return {};
                return Error{Result::Rejected, UNIT_ATTENTION, WAS_RESET, isExecuted};
            };

            CHECK_OK(format(manager, onlyDrive(manager)));
            CHECK(onlyDrive(manager).description == "NEW");
            writeCount = writes - 1; // one was repeated
            reader->unplug();
        }
    }

    std::printf("restarted at each of %d writes\n", writeCount);
}

// The drive does not answer for a moment. That ends the formatting, but it can be tried again.
void testErrorWhileFormatting()
{
    for (const int moment : {1, 3, 10, 20, 30}) {
        const auto reader = UsbTransport::plug(makeCard("OLD"));
        DriveManager manager;
        manager.refresh();
        const Drive old = onlyDrive(manager);

        int writes = 0;
        int errorsLeft = 2;
        reader->onCommand = [&](uint8_t operation, uint32_t) -> MaybeError {
            writes += operation == UsbTransport::WRITE;
            if (writes < moment || errorsLeft == 0)
                return {};

            --errorsLeft;
            return LINK_ERROR;
        };

        CHECK_STATUS(Status::IoError, format(manager, old));
        manager.refreshAll();
        CHECK(onlyDrive(manager).name == "USB1:" && onlyDrive(manager).disk.id == old.disk.id);

        CHECK_OK(format(manager, onlyDrive(manager)));
        CHECK(onlyDrive(manager).description == "NEW");
        reader->unplug();
    }
}

void testUnplugWhileFormatting()
{
    for (const int moment : {1, 3, 10, 20, 30}) {
        const auto card = makeCard("OLD");
        const auto reader = UsbTransport::plug(card);
        DriveManager manager;
        manager.refresh();

        int writes = 0;
        reader->onCommand = [&](uint8_t operation, uint32_t) -> MaybeError {
            if (operation == UsbTransport::WRITE && ++writes == moment)
                reader->unplug();

            return {};
        };

        CHECK_STATUS(Status::DeviceRemoved, format(manager, onlyDrive(manager)));
        manager.refreshAll();
        CHECK(manager.drives().empty());

        const auto next = UsbTransport::plug(card);
        manager.refresh();
        CHECK(moment == 1 ? hasFolder(onlyDrive(manager), "/OLD") : !onlyDrive(manager).volume);
        next->unplug();
    }
}

// Such as "C: E: F:". Drives that are not ready yet are followed by a question mark.
std::string listDrives(const DriveManager& manager)
{
    std::string names;
    for (const Drive& drive : manager.drives())
        names += (names.empty() ? "" : " ") + drive.name + (drive.isGettingReady() ? "?" : "");

    return names;
}

// Like the user interface, which only looks at the drives after the revision has changed.
void waitForDrives(const DriveManager& manager, const std::string& expected)
{
    uint32_t revision = manager.revision();
    while (listDrives(manager) != expected) {
        while (manager.revision() == revision)
            std::this_thread::yield();

        CHECK(manager.revision() > revision);
        revision = manager.revision();
    }
}

// Opening a large F: takes seconds. Everything else can be used meanwhile.
void testLargePartition()
{
    std::map<std::string, std::shared_ptr<Volume>> volumes;
    for (const std::string number : {"1", "2", "6", "8"})
        volumes["\\Device\\Harddisk0\\Partition" + number] =
            openDrives(std::make_shared<RamDisk>(*makeCard("P" + number)), "")[0].volume;

    std::promise<void> opened;
    openKernelVolume = [&volumes, &opened](const std::string& device) {
        if (device.back() == '6')
            opened.get_future().wait();

        const auto volume = volumes.find(device);
        return volume == volumes.end() ? nullptr : volume->second;
    };

    const auto card = makeCard("CARD");
    DriveManager manager;
    manager.openHardDrive();
    CHECK(listDrives(manager) == "C: E:");
    waitForDrives(manager, "C: E: F:?");
    CHECK(hasFolder(manager.drives()[0], "/P2") && hasFolder(manager.drives()[1], "/P1"));

    const auto reader = UsbTransport::plug(card);
    CHECK(listDrives(manager) == "C: E: F:? ?");
    const uint32_t usbDevice = manager.drives()[3].usbDevice; // which it keeps when it gets its name
    manager.refresh();
    CHECK(listDrives(manager) == "C: E: F:? USB1:");
    CHECK(usbDevice != 0 && manager.drives()[3].usbDevice == usbDevice);

    const SpaceInfo before = manager.drives()[1].space;
    CHECK_OK(manager.drives()[1].volume->createFolder("/new"));
    manager.refreshAll();
    CHECK(manager.drives()[1].hasSpace && manager.drives()[1].space.freeBytes < before.freeBytes);

    opened.set_value();
    waitForDrives(manager, "C: E: F: H: USB1:");
    CHECK(hasFolder(manager.drives()[2], "/P6") && hasFolder(manager.drives()[3], "/P8"));

    for (std::thread& thread : startedThreads)
        thread.join();

    CHECK(listDrives(manager) == "C: E: F: H: USB1:");
    reader->unplug();
}

} // namespace

int main()
{
    testLargePartition();
    testFormatting();
    testSeveralPartitions();
    testSwapBeforeFormatting();
    testSwapWhileIdle();
    testSwapWhileOpening();
    testSwapWhileWriting();
    testSwapWhileFormatting(makeCard("A"));
    testSwapWhileFormatting(std::make_shared<Card>(CARD_BYTES)); // nothing on it by which it could be recognized
    testSwapAndRetry();
    testRestart();
    testUnreadableSector();
    testDeadDrive();
    testRestartWhileFormatting();
    testErrorWhileFormatting();
    testUnplugWhileFormatting();

    std::puts("all tests passed");
}
