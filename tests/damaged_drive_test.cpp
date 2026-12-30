// SPDX-License-Identifier: GPL-3.0-or-later
//
// Damages single bytes of healthy drives, as a failing drive does. Nothing else may be lost because of that, and the
// app must not crash.
//
// usage: damaged_drive_test --names <image>        an empty drive of any file system
//        damaged_drive_test --table <image>        a GPT with a single partition
//        damaged_drive_test --boot-sector <image>  an NTFS drive without a partition table

#include "check.h"
#include "core/byte_order.h"
#include "core/drive.h"
#include "operation_support.h"
#include "ram_disk.h"

#include <cstring>

namespace {

using Bytes = RamDisk::Bytes;

const std::string HEALTHY_FOLDER = "Game";

// ---- Names ------------------------------------------------------------------

struct Damage {
    std::string before;
    std::string after;
};

Bytes toUtf16Bytes(const std::string& text)
{
    Bytes bytes;
    for (const char character : text)
        bytes.insert(bytes.end(), {uint8_t(character), 0});

    return bytes;
}

// Folders of exFAT have a checksum for each item. `name` is where the name of an item begins.
void repairExFatChecksum(Bytes& contents, size_t name)
{
    constexpr size_t ITEM_BYTES = 3 * 32; // one record each for the item, its size and its name
    uint8_t* const item = &contents[name - 2 * 32 - 2];
    uint16_t sum = 0;
    for (size_t i = 0; i < ITEM_BYTES; ++i) {
        const bool isChecksum = i == 2 || i == 3;
        if (!isChecksum)
            sum = uint16_t((sum << 15 | sum >> 1) + item[i]);
    }

    writeLittleEndian<uint16_t>(&item[2], sum);
}

// Changes the name wherever it is on the drive, in both ways in which file systems store names.
Bytes damageName(Bytes contents, const std::string& fileSystem, const Damage& damage)
{
    int count = 0;
    const auto replaceAll = [&](const Bytes& before, const Bytes& after) {
        for (auto match = contents.begin();; match += before.size()) {
            match = std::search(match, contents.end(), before.begin(), before.end());
            if (match == contents.end())
                break;

            std::copy(after.begin(), after.end(), match);
            if (fileSystem == "exFAT")
                repairExFatChecksum(contents, match - contents.begin());

            ++count;
        }
    };

    replaceAll(Bytes(damage.before.begin(), damage.before.end()), Bytes(damage.after.begin(), damage.after.end()));
    replaceAll(toUtf16Bytes(damage.before), toUtf16Bytes(damage.after));
    CHECK(count > 0);
    return contents;
}

// Takes all characters away from a name on an NTFS drive.
Bytes emptyName(Bytes contents, const std::string& name)
{
    constexpr int LENGTH_BEFORE_NAME = 2;
    const Bytes stored = toUtf16Bytes(name);
    for (auto match = contents.begin();; ++match) {
        match = std::search(match, contents.end(), stored.begin(), stored.end());
        if (match == contents.end())
            return contents;

        CHECK(match[-LENGTH_BEFORE_NAME] == name.size());
        match[-LENGTH_BEFORE_NAME] = 0;
    }
}

// Deletes everything that the app shows, except for the healthy folder. That one has to stay as it is.
void deleteDamagedItems(Bytes contents)
{
    const std::unique_ptr<Volume> volume = mountImage(std::make_shared<RamDisk>(std::move(contents)));
    std::vector<Entry> entries;
    CHECK_OK(volume->list(path::ROOT, entries));
    for (const Entry& entry : entries) {
        Entry found;
        CHECK_OK(volume->stat(path::join(path::ROOT, entry.name), found));
        CHECK(found.name == entry.name);

        if (entry.name == HEALTHY_FOLDER)
            continue;

        ScriptedListener listener;
        CHECK_OK(FileOperation(listener).remove({*volume, path::ROOT, {entry}}));
        CHECK(listener.errors == 0);
    }

    CHECK(readTree(*volume) == Tree({{"/Game/", ""}, {"/Game/save.txt", "kept"}}));
}

void testNames(const Bytes& emptyDrive)
{
    const std::vector<Damage> damages = {
        {"Game#", "Game/"},    {"Game#", "Game\\"}, {"Game#", "Game."},    {"Game#", "Game "},
        {"Game#", "Game\x01"}, {"GAME#", "GAME/"},  {"GAME#", "GAME\\"},   {"GAME#", "GAME."},
        {"GAME#", "GAME\x01"}, {"GAME#", "/////"},  {"GAME#", R"(\\\\\)"},
    };
    for (const Damage& damage : damages) {
        const auto disk = std::make_shared<RamDisk>(emptyDrive);
        std::unique_ptr<Volume> volume = mountImage(disk);

        CHECK_OK(volume->createFolder("/Game"));
        writeText(*volume, "/Game/save.txt", "kept");
        CHECK_OK(volume->createFolder("/" + damage.before));
        writeText(*volume, "/" + damage.before + "/save.txt", "not needed");
        CHECK_OK(volume->settle());

        const std::string fileSystem = volume->fileSystemName();
        volume.reset();

        deleteDamagedItems(damageName(disk->contents(), fileSystem, damage));
        if (fileSystem == "NTFS")
            deleteDamagedItems(emptyName(disk->contents(), damage.before));
    }
}

// ---- Partition table --------------------------------------------------------

Status statusOf(const std::shared_ptr<RamDisk>& disk)
{
    const std::vector<Drive> drives = openDrives(disk, "");
    CHECK(drives.size() == 1);
    return drives[0].status;
}

void testTable(const Bytes& contents)
{
    constexpr uint64_t FIRST_HEADER = 1, FIRST_ENTRIES = 2;
    const uint64_t backupHeader = contents.size() / RamDisk::SECTOR_BYTES - 1;
    const Bytes zeros(RamDisk::SECTOR_BYTES);
    const RamDisk healthy(contents);
    CHECK_OK(statusOf(healthy.copy()));

    for (const uint64_t sector : {FIRST_HEADER, FIRST_ENTRIES}) {
        const std::shared_ptr<RamDisk> disk = healthy.copy();
        CHECK_OK(disk->write(sector, 1, zeros.data()));
        CHECK_OK(statusOf(disk));

        const std::shared_ptr<RamDisk> defective = healthy.copy();
        defective->setDefect(sector);
        CHECK_OK(statusOf(defective));
        CHECK_OK(defective->write(backupHeader, 1, zeros.data()));
        CHECK_STATUS(Status::IoError, statusOf(defective));
    }
}

// ---- Boot sector ------------------------------------------------------------

// The number of sectors, on which the size of the app's own table depends.
void testBootSector(const Bytes& contents)
{
    constexpr size_t SECTOR_COUNT_OFFSET = 0x28;
    for (int bit = 0; bit < 64; ++bit) {
        Bytes damaged = contents;
        damaged[SECTOR_COUNT_OFFSET + bit / 8] ^= uint8_t(1 << bit % 8);
        const std::vector<Drive> drives = openDrives(std::make_shared<RamDisk>(std::move(damaged)), "");
        CHECK(drives.size() == 1);

        const uint64_t sectorCount = contents.size() / RamDisk::SECTOR_BYTES;
        if (sectorCount >> bit == 0) // the drive claims to be larger than it is
            CHECK(!drives[0].volume);
    }
}

} // namespace

int main(int argumentCount, char** arguments)
{
    CHECK(argumentCount == 3);
    const std::string test = arguments[1];
    const Bytes contents = loadImage(arguments[2])->contents();
    if (test == "--names")
        testNames(contents);
    else if (test == "--table")
        testTable(contents);
    else if (test == "--boot-sector")
        testBootSector(contents);
    else
        return 1;
}
