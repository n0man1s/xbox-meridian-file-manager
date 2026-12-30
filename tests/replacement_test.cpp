// SPDX-License-Identifier: GPL-3.0-or-later
//
// Replaces and renames files under bad conditions. Whatever happens, neither the old nor the new
// contents may get lost before the others are complete and in place.
//
// usage: replacement_test failures <image>        lets every request of the disk fail, one or a few in a row
//        replacement_test growing-folder <image>  the same with new files in a folder that needs more space for them
//        replacement_test growing-root <image>    and in the root folder
//        replacement_test growing-broken-folder <image>  only exFAT: continues with a damaged folder
//        replacement_test full-folder <image>     in a root folder without a free entry
//        replacement_test full-drive <image>      many small files on a drive without free space
//        replacement_test full-both <image>       in a folder without a free entry on a drive without free space
//        replacement_test scattered <image>       a file for which NTFS has space, but not for the list of its pieces
//        replacement_test large-drive <image>     a file of 10 MB on a full NTFS drive of more than 16 GB

#include "image_device.h"
#include "operation_support.h"
#include "ram_disk.h"
#include "volume_support.h"

#include <algorithm>

namespace {

const std::string OLD_TEXT(20000, 'o');
const std::string NEW_TEXT(50000, 'n');
const std::string OTHER_TEXT(OLD_TEXT.size() + NEW_TEXT.size(), 'x');
constexpr uint32_t SECTOR_BYTES = RamDisk::SECTOR_BYTES;

// ---- Failing requests -------------------------------------------------------

// Tries again a few times and then skips.
class PatientListener final : public OperationListener {
public:
    explicit PatientListener(int retries) : retriesLeft_(retries) {}

    int errors = 0;

    void onProgress(const Progress&) override {}
    bool isCancelRequested() override { return false; }

    ConflictAnswer askAboutConflict(const Entry&, const Entry&, const char*) override
    {
        return ConflictAnswer::Replace;
    }

    ErrorAnswer askAboutError(const std::string&, Status) override
    {
        ++errors;
        return retriesLeft_-- > 0 ? ErrorAnswer::Retry : ErrorAnswer::Skip;
    }

    bool askAboutSpace(uint64_t, uint64_t) override { return true; }

private:
    int retriesLeft_;
};

// The contents of the readable files in a folder. Damaged ones are left out.
Tree readFolder(Volume& volume, const std::string& folder)
{
    Tree files;
    std::vector<Entry> entries;
    if (volume.list(folder, entries) != Status::Ok)
        return files;

    for (const Entry& entry : entries) {
        std::unique_ptr<FileReader> reader;
        if (entry.isFolder || volume.openFile(path::join(folder, entry.name), reader) != Status::Ok)
            continue;

        std::string text(NEW_TEXT.size() + 1, '\0');
        uint32_t count = 0;
        if (reader->read(text.data(), uint32_t(text.size()), count) == Status::Ok)
            files[entry.name] = text.substr(0, count);
    }

    return files;
}

int count(const Tree& files, const std::string& text)
{
    return int(std::count_if(files.begin(), files.end(), [&](const auto& file) { return file.second == text; }));
}

enum class Action { Copy, Move, MoveWithinDrive };

constexpr int ENOUGH_RETRIES = 3;

// Returns false if the operation was over before the first of the failing requests came. With enough
// retries, everything has to succeed.
bool replaceWithFailure(const RamDisk& prepared, Action action, int retries, uint64_t failingRequest, int failures)
{
    const auto sourceDisk = prepared.copy();
    const auto targetDisk = prepared.copy();
    PatientListener listener(retries);
    Status status;
    {
        const std::unique_ptr<Volume> source = mountImage(sourceDisk);
        const std::unique_ptr<Volume> target = mountImage(targetDisk);
        Volume& from = action == Action::MoveWithinDrive ? *target : *source;
        const Selection selection = select(from, "/new", {"game.bin"});

        targetDisk->failAt(failingRequest, Status::IoError, uint64_t(failures));
        FileOperation operation(listener);
        status = action == Action::Copy ? operation.copy(selection, *target, "/old")
                                        : operation.move(selection, *target, "/old");
    }

    const bool hasFailed = targetDisk->hasFailed();
    targetDisk->stopFailing();

    const std::unique_ptr<Volume> source = mountImage(action == Action::MoveWithinDrive ? targetDisk : sourceDisk);
    const std::unique_ptr<Volume> target = mountImage(targetDisk);
    const Tree sources = readFolder(*source, "/new");
    const Tree targets = readFolder(*target, "/old");

    const int newCount = count(sources, NEW_TEXT) + count(targets, NEW_TEXT);
    CHECK(newCount > 0 && count(targets, OLD_TEXT) + count(targets, NEW_TEXT) > 0);

    if (action == Action::MoveWithinDrive && (failures == 1 || retries > 0))
        CHECK(newCount == 1); // two files would share their clusters

    const bool isWritable = target->isWritable(); // NTFS refuses all changes after some failures
    const bool canSucceed = listener.errors == 0 || (isWritable && retries > 0);
    if (canSucceed && status == Status::Ok) { // the last flush is not tried again, but reported
        CHECK(targets == Tree({{"game.bin", NEW_TEXT}}));
        CHECK(sources.empty() == (action != Action::Copy));
    }

    return hasFailed;
}

void replaceWithFailures(const std::string& image)
{
    const auto disk = loadImage(image);
    {
        const std::unique_ptr<Volume> volume = mountImage(disk);
        CHECK_OK(volume->createFolder("/old"));
        CHECK_OK(volume->createFolder("/new"));
        writeText(*volume, "/old/game.bin", OLD_TEXT);
        writeText(*volume, "/new/game.bin", NEW_TEXT);
        CHECK_OK(volume->settle());
    }

    for (const Action action : {Action::Copy, Action::Move, Action::MoveWithinDrive}) {
        for (const int retries : {0, ENOUGH_RETRIES}) {
            for (int failures = 1; failures <= ENOUGH_RETRIES; ++failures) {
                uint64_t request = 0;
                while (replaceWithFailure(*disk, action, retries, request, failures))
                    ++request;

                std::printf("%llu requests\n", static_cast<unsigned long long>(request));
                CHECK(request > 5);
            }
        }
    }
}

// An item must have either its old or its new name. With two of them, deleting one would destroy the other. If the
// drive was pulled out, it can have both until it is renamed again.
bool renameWithFailure(const RamDisk& prepared, const std::string& from, const std::string& to, uint64_t failingRequest,
                       Status failure)
{
    std::shared_ptr<RamDisk> disk = prepared.copy();
    std::unique_ptr<Volume> volume = mountImage(disk);
    const Tree before = readTree(*volume);
    Tree after;
    for (const auto& [path, text] : before) {
        const bool isAffected = path::isSameOrInside(path, from);
        after[isAffected ? to + path.substr(from.size()) : path] = text;
    }

    disk->failAt(failingRequest, failure);
    const Status status = volume->rename(from, to);
    const bool hasFailed = disk->hasFailed();

    if (failure == Status::IoError)
        disk->stopFailing();

    const Status settled = volume->settle();
    disk = disk->copy();
    volume = mountImage(disk);
    if (!volume->isWritable()) { // NTFS may have done half of it, and leaves the rest to Windows
        CHECK(firstError(status, settled) != Status::Ok);
        return hasFailed;
    }

    const Tree result = readTree(*volume);
    CHECK(result == after || (status != Status::Ok && (result == before || failure == Status::DeviceRemoved)));

    if (result != after) {
        CHECK_OK(volume->rename(from, to));
        CHECK(readTree(*volume) == after);
    }

    return hasFailed;
}

void renameWithFailures(const std::string& image)
{
    Attributes readOnly;
    readOnly.readOnly = true;

    const auto disk = loadImage(image);
    {
        const std::unique_ptr<Volume> volume = mountImage(disk);
        CHECK_OK(volume->createFolder("/a"));
        CHECK_OK(volume->createFolder("/b"));
        CHECK_OK(volume->createFolder("/a/folder"));
        writeText(*volume, "/a/folder/inside.txt", OLD_TEXT);

        for (int i = 0; i < 40; ++i) // so that the old and the new name are in different sectors
            writeText(*volume, "/a/other file " + std::to_string(i), "");

        writeText(*volume, "/a/a longer name.txt", NEW_TEXT);
        writeText(*volume, "/a/protected.txt", "protected", readOnly);
        CHECK_OK(volume->settle());
    }

    const std::pair<std::string, std::string> renames[] = {
        {"/a/folder", "/a/Folder"},
        {"/a/folder", "/a/renamed"},
        {"/a/folder", "/b/folder"},
        {"/a/folder", "/folder"},
        {"/a/a longer name.txt", "/a/A longer NAME.txt"},
        {"/a/a longer name.txt", "/a/ALONGE~1.TXT"}, // on FAT, the file has this name already
        {"/a/a longer name.txt", "/b/a longer name.txt"},
        {"/a/protected.txt", "/a/PROTECTED.txt"},
        {"/a/protected.txt", "/b/protected.txt"},
    };
    for (const auto& [from, to] : renames) {
        for (const Status failure : {Status::IoError, Status::DeviceRemoved}) {
            uint64_t request = 0;
            while (renameWithFailure(*disk, from, to, request, failure))
                ++request;

            std::printf("%llu requests to rename %s\n", static_cast<unsigned long long>(request), from.c_str());
            CHECK(request > 0);
        }
    }
}

// Deletes one file and gives up writing another while a request fails. If one of them stays, no other file may get its
// place on the disk.
bool removeWithFailure(const RamDisk& prepared, uint64_t failingRequest)
{
    const auto disk = prepared.copy();
    std::unique_ptr<Volume> volume = mountImage(disk);

    disk->failAt(failingRequest, Status::IoError);
    const Status removed = volume->remove("/deleted.txt");
    {
        std::unique_ptr<FileWriter> writer; // removes what it has written
        if (volume->createFile("/given up.txt", NEW_TEXT.size(), writer) == Status::Ok)
            (void)writer->write(NEW_TEXT.data(), uint32_t(NEW_TEXT.size()));
    }

    const bool hasFailed = disk->hasFailed();
    disk->stopFailing();

    if (!volume->isWritable()) // NTFS refuses all changes after some failures, so nothing else can take the place
        return hasFailed;

    writeText(*volume, "/other.txt", OTHER_TEXT);
    CHECK_OK(volume->settle());

    volume = mountImage(disk);
    Tree tree = readTree(*volume);
    CHECK(tree["/other.txt"] == OTHER_TEXT);
    CHECK(tree["/deleted.txt"].empty() || (removed != Status::Ok && tree["/deleted.txt"] == OLD_TEXT));
    CHECK(tree["/given up.txt"] == NEW_TEXT.substr(0, tree["/given up.txt"].size()));

    return hasFailed;
}

void removeWithFailures(const std::string& image)
{
    const auto disk = loadImage(image);
    {
        const std::unique_ptr<Volume> volume = mountImage(disk);
        writeText(*volume, "/deleted.txt", OLD_TEXT);
        CHECK_OK(volume->settle());
    }

    uint64_t request = 0;
    while (removeWithFailure(*disk, request))
        ++request;

    std::printf("%llu requests to delete files\n", static_cast<unsigned long long>(request));
    CHECK(request > 5);
}

// Creates a file while a request fails. If it does not become complete, it may not have clusters that count as free, or
// give back those of other files. Then the next files would share a place with one of them.
bool createFileWithFailure(const RamDisk& prepared, uint64_t failingRequest, bool isPulledOut)
{
    std::shared_ptr<RamDisk> disk = prepared.copy();
    std::unique_ptr<Volume> volume = mountImage(disk);
    Tree expected = readTree(*volume);

    disk->failAt(failingRequest, Status::IoError);
    {
        std::unique_ptr<FileWriter> writer;
        Status status = volume->createFile("/given up.txt", NEW_TEXT.size(), writer);
        if (status == Status::Ok)
            status = writer->write(NEW_TEXT.data(), uint32_t(NEW_TEXT.size()));

        Attributes attributes;
        attributes.hidden = true; // some file systems store them after everything else
        if (status == Status::Ok)
            (void)writer->commit({2004, 6, 15, 12, 0, 0}, attributes);
    }

    const bool hasFailed = disk->hasFailed();
    disk->stopFailing();

    const auto plugInAgain = [&] {
        disk = disk->copy(); // without what the volume still holds back
        volume = mountImage(disk);
    };

    if (isPulledOut)
        plugInAgain();

    if (!volume->isWritable()) // NTFS refuses all changes after some failures
        return hasFailed;

    writeText(*volume, "/other.txt", OTHER_TEXT);
    expected["/other.txt"] = OTHER_TEXT;
    CHECK_OK(volume->settle());
    plugInAgain();

    const Tree tree = readTree(*volume);
    if (const auto givenUp = tree.find("/given up.txt"); givenUp != tree.end()) {
        CHECK(givenUp->second == NEW_TEXT.substr(0, givenUp->second.size()));
        CHECK_OK(volume->remove("/given up.txt"));
        CHECK_OK(volume->settle());
        plugInAgain();
    }

    writeText(*volume, "/last.txt", OTHER_TEXT);
    expected["/last.txt"] = OTHER_TEXT;
    CHECK(readTree(*volume) == expected);

    return hasFailed;
}

void createFileWithFailures(const RamDisk& prepared)
{
    for (const bool isPulledOut : {false, true}) {
        uint64_t request = 0;
        while (createFileWithFailure(prepared, request, isPulledOut))
            ++request;

        std::printf("%llu requests to create a file\n", static_cast<unsigned long long>(request));
        CHECK(request > 5);
    }
}

// The same in the gaps between other files.
void createScatteredFileWithFailures(const std::string& image)
{
    constexpr int COUNT = 200;
    const std::string text(4000, 's');
    const auto disk = loadImage(image);
    std::unique_ptr<Volume> volume;

    // A drive that was just plugged in is filled from its beginning.
    const auto plugIn = [&] {
        if (volume)
            CHECK_OK(volume->settle());

        volume = mountImage(disk);
    };

    // Leaves gaps of one file each.
    const auto createEverySecond = [&](const std::string& folder, int count) {
        for (int i = 0; i < count; ++i)
            writeText(*volume, folder + std::to_string(i), text);

        for (int i = 0; i < count; i += 2)
            CHECK_OK(volume->remove(folder + std::to_string(i)));
    };

    plugIn();
    CHECK_OK(volume->createFolder("/a"));
    CHECK_OK(volume->createFolder("/b"));
    createEverySecond("/a/", 2 * COUNT);

    plugIn();
    // exFAT leaves the list of a file's clusters on the drive when the file is deleted.
    writeText(*volume, "/deleted.txt", std::string(COUNT * text.size(), 'd'));
    CHECK_OK(volume->remove("/deleted.txt"));

    plugIn();
    createEverySecond("/b/", COUNT);
    plugIn();

    createFileWithFailures(*disk);
}

// Creates a folder, or moves items into one that has to grow for them, while a request fails. Then the drive is plugged
// in again, and the user moves the rest. Nothing may get lost, appear from nowhere, or share its place with another
// file.
bool enlargeFolderWithFailure(const RamDisk& prepared, const Tree& expected, bool isCreating, uint64_t failingRequest,
                              Status failure)
{
    std::shared_ptr<RamDisk> disk = prepared.copy();
    std::unique_ptr<Volume> volume = mountImage(disk);
    PatientListener listener(ENOUGH_RETRIES);
    std::vector<Entry> items;
    CHECK_OK(volume->list("/new", items));

    disk->failAt(failingRequest, failure);
    if (isCreating)
        (void)volume->createFolder("/created");
    else
        (void)FileOperation(listener).move({*volume, "/new", items}, *volume, "/full");

    const bool hasFailed = disk->hasFailed();
    const bool isComplete = !isCreating && failure == Status::IoError && volume->isWritable();

    disk = disk->copy();
    volume = mountImage(disk);
    if (!volume->isWritable()) // NTFS refuses all changes until it is repaired
        return hasFailed;

    CHECK_OK(volume->list("/new", items));
    CHECK(items.empty() || !isComplete);
    CHECK_OK(FileOperation(listener).move({*volume, "/new", items}, *volume, "/full"));
    writeText(*volume, "/other.txt", OTHER_TEXT);
    CHECK_OK(volume->settle());

    volume = mountImage(disk);
    Tree tree = readTree(*volume);
    CHECK(tree["/other.txt"] == OTHER_TEXT);
    tree.erase("/other.txt");
    tree.erase("/created/");
    CHECK(tree == expected);

    return hasFailed;
}

void enlargeFolderWithFailures(const std::string& image)
{
    const auto disk = loadImage(image);
    Tree expected;
    {
        const std::unique_ptr<Volume> volume = mountImage(disk);
        CHECK_OK(volume->createFolder("/full"));
        for (int i = 0; i < 256; ++i) // as many as one cluster of a FATX folder can have here
            writeText(*volume, "/full/" + std::to_string(i), "");

        CHECK_OK(volume->createFolder("/new"));
        expected = readTree(*volume);

        CHECK_OK(volume->createFolder("/new/folder"));
        const std::pair<std::string, std::string> files[] = {
            {"/a.txt", OLD_TEXT}, {"/b.txt", NEW_TEXT}, {"/folder/inside.txt", OLD_TEXT}};
        for (const auto& [path, text] : files) {
            writeText(*volume, "/new" + path, text);
            expected["/full" + path] = text;
        }

        expected["/full/folder/"] = "";

        // The free space of a used drive is not empty. This would look like many files in a folder.
        writeText(*volume, "/deleted.txt", std::string(2000000, ' '));
        CHECK_OK(volume->remove("/deleted.txt"));
        CHECK_OK(volume->settle());
    }

    for (const bool isCreating : {false, true}) {
        for (const Status failure : {Status::IoError, Status::DeviceRemoved}) {
            uint64_t request = 0;
            while (enlargeFolderWithFailure(*disk, expected, isCreating, request, failure))
                ++request;

            std::printf("%llu requests to enlarge a folder\n", static_cast<unsigned long long>(request));
            CHECK(request > 2);
        }
    }
}

// Looks at an exFAT folder in the way that the specification describes, without FatFs.
class ExfatFolder {
public:
    // The first folder with that name.
    ExfatFolder(RamDisk& disk, const std::string& name) : disk_(disk), bytes_(disk.contents())
    {
        std::string nameEntry = {'\xC1', '\0'};
        for (const char letter : name)
            nameEntry += {letter, '\0'};

        nameEntry.resize(ENTRY_BYTES);
        streamEntry_ = find(nameEntry) - ENTRY_BYTES;
        CHECK(bytes_[streamEntry_] == 0xC0 && bytes_[streamEntry_ - ENTRY_BYTES] == 0x85);

        const uint32_t firstCluster = number(streamEntry_ + 20);
        const bool isContiguous = bytes_[streamEntry_ + 1] & 2;
        if (isContiguous) {
            for (uint32_t i = 0; i < size() / clusterBytes(); ++i)
                clusters_.push_back(firstCluster + i);
        } else {
            for (uint32_t cluster = firstCluster; cluster >= 2 && cluster != LAST_CLUSTER;
                 cluster = number(tableEntry(cluster))) {
                clusters_.push_back(cluster);
                CHECK(clusters_.size() <= number(92)); // otherwise the list leads back into itself
            }
        }

        CHECK(clusters_.size() * clusterBytes() >= size());
    }

    // Everything else reads a folder only as far as its size says, while this app follows its list of clusters. So a
    // file behind the size is there for the app, but missing on a computer.
    bool hasEntriesBehindItsSize() const
    {
        for (size_t i = size() / clusterBytes(); i < clusters_.size(); ++i) {
            for (uint32_t entry = 0; entry < clusterBytes(); entry += ENTRY_BYTES) {
                if (bytes_[positionOf(clusters_[i]) + entry] & 0x80)
                    return true;
            }
        }

        return false;
    }

    // The damage that a failed write can do to a folder that grows, in a program without precautions against it.
    void excludeLastCluster()
    {
        const uint32_t newSize = size() - clusterBytes();
        const size_t firstEntry = streamEntry_ - ENTRY_BYTES;
        std::memcpy(&bytes_[streamEntry_ + 8], &newSize, sizeof newSize);
        std::memcpy(&bytes_[streamEntry_ + 24], &newSize, sizeof newSize);

        uint16_t sum = 0;
        for (size_t i = 0; i < 3 * ENTRY_BYTES; ++i) {
            if (i != 2 && i != 3)
                sum = uint16_t((sum << 15 | sum >> 1) + bytes_[firstEntry + i]);
        }

        std::memcpy(&bytes_[firstEntry + 2], &sum, sizeof sum);
        writeSectorOf(firstEntry);
        writeSectorOf(streamEntry_);
    }

    void linkToUnusedCluster() { link(clusters_.back(), number(92) + 1); }

    void linkToFileWith(const std::string& text)
    {
        const uint32_t cluster = clusterAt(find(text));
        link(cluster, LAST_CLUSTER); // what a deleted file has left there, unused by the new one
        link(clusters_.back(), cluster);
    }

    void excludeLastClusterAndLinkToFirst()
    {
        excludeLastCluster();
        link(clusters_.back(), clusters_.front());
    }

    void excludeLastClusterWithOtherData()
    {
        excludeLastCluster();
        const size_t lastEntry = positionOf(clusters_.back()) + clusterBytes() - ENTRY_BYTES;
        bytes_[lastEntry] = 'x';
        writeSectorOf(lastEntry);
    }

    void markLastClusterAsFree()
    {
        size_t bitmapEntry = positionOf(number(96)); // in the root folder
        while (bytes_[bitmapEntry] != 0x81)
            bitmapEntry += ENTRY_BYTES;

        const uint32_t bit = clusters_.back() - 2;
        const size_t position = positionOf(number(bitmapEntry + 20)) + bit / 8;
        CHECK(bytes_[position] & 1 << bit % 8);
        bytes_[position] &= uint8_t(~(1 << bit % 8));
        writeSectorOf(position);
    }

private:
    static constexpr size_t ENTRY_BYTES = 32;
    static constexpr uint32_t LAST_CLUSTER = 0xFFFFFFFF;

    size_t find(const std::string& text) const
    {
        const auto found = std::search(bytes_.begin(), bytes_.end(), text.begin(), text.end(),
                                       [](uint8_t byte, char expected) { return byte == uint8_t(expected); });
        CHECK(found != bytes_.end());
        return size_t(found - bytes_.begin());
    }

    uint32_t number(size_t position) const
    {
        uint32_t value;
        std::memcpy(&value, &bytes_[position], sizeof value);
        return value;
    }

    uint32_t clusterBytes() const { return SECTOR_BYTES << bytes_[109]; }
    uint32_t size() const { return number(streamEntry_ + 24); }
    size_t tableEntry(uint32_t cluster) const { return size_t(number(80)) * SECTOR_BYTES + cluster * 4; }
    size_t firstClusterPosition() const { return size_t(number(88)) * SECTOR_BYTES; }
    size_t positionOf(uint32_t cluster) const { return firstClusterPosition() + size_t(cluster - 2) * clusterBytes(); }

    uint32_t clusterAt(size_t position) const
    {
        return uint32_t((position - firstClusterPosition()) / clusterBytes()) + 2;
    }

    void link(uint32_t cluster, uint32_t nextCluster)
    {
        const size_t entry = tableEntry(cluster);
        std::memcpy(&bytes_[entry], &nextCluster, sizeof nextCluster);
        writeSectorOf(entry);
    }

    void writeSectorOf(size_t position)
    {
        const size_t sector = position / SECTOR_BYTES;
        CHECK_OK(disk_.write(sector, 1, &bytes_[sector * SECTOR_BYTES]));
    }

    RamDisk& disk_;
    RamDisk::Bytes bytes_;
    size_t streamEntry_;
    std::vector<uint32_t> clusters_;
};

// Creates a file for which its folder has to grow while a request fails, and then another one. What is reported as
// written has to be there, for other systems as well, and nothing may appear from nowhere.
bool growFolderWithFailure(const RamDisk& prepared, const std::string& folder, uint64_t failingRequest, Status failure)
{
    std::shared_ptr<RamDisk> disk = prepared.copy();
    std::unique_ptr<Volume> volume = mountImage(disk);
    const std::string firstPath = path::join(folder,
                                             std::string(volume->nameRules().maxLength, 'f')); // can need two clusters
    const std::string secondPath = path::join(folder, "second.txt");
    Tree expected = readTree(*volume);

    disk->failAt(failingRequest, failure);
    Status status;
    {
        std::unique_ptr<FileWriter> writer; // removes the file if it is not complete
        status = volume->createFile(firstPath, OLD_TEXT.size(), writer);
        if (status == Status::Ok)
            status = writer->write(OLD_TEXT.data(), uint32_t(OLD_TEXT.size()));

        if (status == Status::Ok)
            status = writer->commit({2004, 6, 15, 12, 0, 0}, {});
    }

    status = firstError(status, volume->settle());
    const bool hasFailed = disk->hasFailed();
    disk->stopFailing();

    if (failure == Status::DeviceRemoved) {
        disk = disk->copy();
        volume = mountImage(disk);
    }

    if (!volume->isWritable()) // NTFS refuses all changes until it is repaired
        return hasFailed;

    writeText(*volume, secondPath, NEW_TEXT);
    CHECK_OK(volume->settle());

    volume = mountImage(disk);
    Tree tree = readTree(*volume);
    const std::string first = tree[firstPath];
    CHECK(first == OLD_TEXT || (status != Status::Ok && first == OLD_TEXT.substr(0, first.size())));

    tree.erase(firstPath);
    expected[secondPath] = NEW_TEXT;
    CHECK(tree == expected);

    if (volume->fileSystemName() == std::string("exFAT") && folder != path::ROOT)
        CHECK(!ExfatFolder(*disk, path::nameOf(folder)).hasEntriesBehindItsSize());

    return hasFailed;
}

// Several times, each time with one more cluster in the folder. They are next to each other or scattered.
void growFolderWithFailures(const std::string& image, const std::string& folder)
{
    for (const bool isScattered : {false, true}) {
        const auto disk = loadImage(image);
        const std::unique_ptr<Volume> volume = mountImage(disk);
        CHECK_OK(volume->createFolder("/folder"));
        CHECK_OK(volume->createFolder("/other"));

        // The free space of a used drive is not empty. This would look like many files in a folder.
        writeText(*volume, "/deleted.txt", std::string(2000000, ' '));
        CHECK_OK(volume->remove("/deleted.txt"));
        CHECK_OK(volume->settle());

        uint64_t freeBytes = querySpace(*volume).freeBytes;
        for (int file = 0, growths = 0; growths < 3; ++file) {
            const std::shared_ptr<RamDisk> prepared = disk->copy();
            writeText(*volume, path::join(folder, std::to_string(file)), "");
            CHECK_OK(volume->settle());
            if (querySpace(*volume).freeBytes == freeBytes)
                continue;

            ++growths;

            for (const Status failure : {Status::IoError, Status::DeviceRemoved}) {
                uint64_t request = 0;
                while (growFolderWithFailure(*prepared, folder, request, failure))
                    ++request;

                std::printf("%llu requests to grow a folder of %d files\n", static_cast<unsigned long long>(request),
                            file);
                CHECK(request > 2);
            }

            if (isScattered)
                writeText(*volume, "/other/" + std::to_string(growths), "x");

            freeBytes = querySpace(*volume).freeBytes;
        }
    }
}

// If a write fails while an exFAT folder grows, a program without precautions can leave it with files behind its
// size, or linked to a cluster that is not its own. Such files must come back, and such a cluster must stay out.
void growBrokenExfatFolder(const std::string& image)
{
    const auto disk = loadImage(image);
    std::unique_ptr<Volume> volume = mountImage(disk);
    CHECK_OK(volume->createFolder("/folder"));
    CHECK_OK(volume->createFolder("/other"));

    int fileCount = 0;
    const auto growFolder = [&](int growths) {
        uint64_t freeBytes = querySpace(*volume).freeBytes;
        while (growths > 0) {
            writeText(*volume, "/folder/" + std::to_string(fileCount++), "");
            if (querySpace(*volume).freeBytes == freeBytes)
                continue;

            --growths;
            writeText(*volume, "/other/" + std::to_string(fileCount), "x"); // takes the next cluster
            freeBytes = querySpace(*volume).freeBytes;
        }

        CHECK_OK(volume->settle());
    };

    const auto damage = [&](void (ExfatFolder::*change)()) {
        const Tree expected = readTree(*volume);
        volume.reset();

        ExfatFolder folder(*disk, "folder");
        CHECK(!folder.hasEntriesBehindItsSize());
        (folder.*change)();

        volume = mountImage(disk);
        CHECK(readTree(*volume) == expected);
    };

    for (const auto change : {&ExfatFolder::excludeLastCluster, &ExfatFolder::linkToUnusedCluster,
                              &ExfatFolder::excludeLastClusterAndLinkToFirst}) {
        growFolder(2);
        damage(change);
        growFolder(2);

        CHECK(!ExfatFolder(*disk, "folder").hasEntriesBehindItsSize());
        volume = mountImage(disk);
        CHECK(readFolder(*volume, "/folder").size() == size_t(fileCount));
    }

    // The last cluster of the folder is not cleared as if it was a new one, although it counts as free.
    std::unique_ptr<FileWriter> writer;
    growFolder(1);
    damage(&ExfatFolder::markLastClusterAsFree);

    while (volume->createFile("/folder/" + std::to_string(fileCount), 0, writer) == Status::Ok) {
        CHECK_OK(writer->commit({}, {}));
        ++fileCount;
    }

    CHECK(readFolder(*volume, "/folder").size() == size_t(fileCount));
    growFolder(1);

    // With other data beside them, the files stay readable, but there are no new ones in that cluster.
    growFolder(1);
    damage(&ExfatFolder::excludeLastClusterWithOtherData);
    CHECK_STATUS(Status::Corrupt, volume->createFile("/folder/new", 0, writer));
    CHECK(readFolder(*volume, "/folder").size() == size_t(fileCount));

    // FatFs has to look at all clusters before it takes a folder for empty.
    for (int file = 0; file < fileCount - 1; ++file)
        CHECK_OK(volume->remove("/folder/" + std::to_string(file)));

    CHECK_STATUS(Status::DirectoryNotEmpty, volume->remove("/folder"));
    CHECK_OK(volume->remove("/folder/" + std::to_string(fileCount - 1)));

    // A file that the folder is linked to by mistake keeps its place when the folder is deleted.
    writeText(*volume, "/other.txt", OTHER_TEXT);
    CHECK_OK(volume->settle());
    volume.reset();
    ExfatFolder(*disk, "folder").linkToFileWith(OTHER_TEXT);
    volume = mountImage(disk);

    Tree expected = readTree(*volume);
    CHECK_OK(volume->remove("/folder"));
    expected.erase("/folder/");
    CHECK(readTree(*volume) == expected);

    const uint64_t freeBytes = querySpace(*volume).freeBytes;
    volume = mountImage(disk);
    CHECK(querySpace(*volume).freeBytes == freeBytes);

    writeText(*volume, "/new.txt", std::string(size_t(freeBytes), 'n'));
    CHECK(readText(*volume, "/other.txt") == OTHER_TEXT);
}

// Copies a folder tree while a request fails. What is reported as copied has to be there.
bool copyTreeWithFailure(const RamDisk& empty, Volume& source, const Tree& expected, uint64_t failingRequest)
{
    const auto disk = empty.copy();
    std::unique_ptr<Volume> target = mountImage(disk);
    const Selection selection = select(source, "/", {"tree"});
    PatientListener listener(1);

    disk->failAt(failingRequest, Status::IoError);
    const Status status = FileOperation(listener).copy(selection, *target, "/");
    const bool hasFailed = disk->hasFailed();
    disk->stopFailing();

    target.reset();
    target = mountImage(disk);
    if (status == Status::Ok && target->isWritable())
        CHECK(readTree(*target) == expected);

    CHECK(!hasFailed || status != Status::Ok || listener.errors > 0 || readTree(*target) == expected);
    return hasFailed;
}

void copyTreeWithFailures(const std::string& image)
{
    const std::shared_ptr<RamDisk> empty = loadImage(image);
    const std::unique_ptr<Volume> source = mountImage(empty->copy());
    CHECK_OK(source->createFolder("/tree"));
    for (int i = 0; i < 48; ++i) {
        const std::string folder = "/tree/" + std::to_string(i / 4);
        if (i % 4 == 0)
            CHECK_OK(source->createFolder(folder));

        writeText(*source, folder + "/file " + std::to_string(i),
                  std::string(size_t(i * 397 % 9000), char('a' + i % 26)));
    }

    const Tree expected = readTree(*source);
    uint64_t request = 0;
    while (copyTreeWithFailure(*empty, *source, expected, request))
        ++request;

    std::printf("%llu requests to copy a tree\n", static_cast<unsigned long long>(request));
    CHECK(request > 50);
}

const std::string MARK = "Here starts the large file";

// The number of the cluster in which the last file with MARK starts. Only for FAT16 with clusters of one sector.
uint32_t clusterOfLastMark(const RamDisk::Bytes& disk)
{
    const auto number = [&](size_t position) { return uint32_t(disk[position] | disk[position + 1] << 8); };
    const uint32_t tables = disk[16] * number(22);
    const uint32_t rootFolder = number(17) * 32 / SECTOR_BYTES;
    const uint32_t firstDataSector = number(14) + tables + rootFolder;

    const auto mark = std::find_end(disk.begin(), disk.end(), MARK.begin(), MARK.end());
    return uint32_t(mark - disk.begin()) / SECTOR_BYTES - firstDataSector + 2;
}

// Copies a file within a FAT16 volume so that its list of clusters goes on in another sector of the table just when
// the next part of the original is read. Then it is this reading that has to report a failed write.
void copyAcrossTableSectors(const std::string& image)
{
    const std::shared_ptr<RamDisk> empty = loadImage(image);
    const std::string text = MARK + std::string(270000, 't');

    const auto prepare = [&](uint32_t fillerClusters) {
        const std::shared_ptr<RamDisk> disk = empty->copy();
        const std::unique_ptr<Volume> volume = mountImage(disk);
        CHECK_OK(volume->createFolder("/copy"));
        writeText(*volume, "/large.bin", text);
        writeText(*volume, "/filler.bin", std::string(fillerClusters * SECTOR_BYTES, 'f'));
        return disk;
    };

    // Returns false if the operation was over before the failing request came.
    const auto copy = [&](const std::shared_ptr<RamDisk>& disk, uint64_t failingRequest) {
        std::unique_ptr<Volume> volume = mountImage(disk);
        const Selection selection = select(*volume, "/", {"large.bin"});
        PatientListener listener(1);

        disk->failAt(failingRequest, Status::IoError);
        const Status status = FileOperation(listener).copy(selection, *volume, "/copy");
        const bool hasFailed = disk->hasFailed();
        disk->stopFailing();

        volume.reset();
        CHECK(status != Status::Ok || readTree(*mountImage(disk)).at("/copy/large.bin") == text);
        return hasFailed;
    };

    constexpr uint32_t ENTRIES = SECTOR_BYTES / 2; // in a sector of the table
    constexpr uint64_t NEVER = 1000000;

    const std::shared_ptr<RamDisk> firstDisk = prepare(1);
    CHECK(!copy(firstDisk, NEVER));
    const uint32_t cluster = clusterOfLastMark(firstDisk->contents());
    const std::shared_ptr<RamDisk> prepared = prepare(1 + (ENTRIES + 1 - cluster % ENTRIES) % ENTRIES);

    std::shared_ptr<RamDisk> disk = prepared->copy();
    for (uint64_t request = 0; copy(disk, request); ++request)
        disk = prepared->copy();

    CHECK(clusterOfLastMark(disk->contents()) % ENTRIES == 1);
}

// ---- No room ----------------------------------------------------------------

void testFullFolder(const std::string& image)
{
    const std::unique_ptr<Volume> volume = mountImage(std::make_shared<ImageDevice>(image));
    const std::unique_ptr<Volume> source = mountImage(loadImage(image));
    writeText(*source, "/ReadMe.txt", "copied");
    CHECK_OK(volume->createFolder("/sub"));
    writeText(*volume, "/sub/ReadMe.txt", "moved");
    writeText(*volume, "/README.TXT", "old");

    Status status = Status::Ok;
    int count = 0;
    for (; status == Status::Ok; ++count)
        status = volume->createFolder("/" + std::to_string(count));

    CHECK_STATUS(Status::DirectoryFull, status);
    std::printf("full with %d folders\n", count);

    ScriptedListener listener;
    listener.conflictAnswer = ConflictAnswer::Replace;
    CHECK_OK(FileOperation(listener).copy(select(*source, "/", {"ReadMe.txt"}), *volume, "/"));
    CHECK(readFolder(*volume, "/") == Tree({{"README.TXT", "copied"}}));

    CHECK_OK(FileOperation(listener).move(select(*volume, "/sub", {"ReadMe.txt"}), *volume, "/"));
    CHECK(readFolder(*volume, "/") == Tree({{"README.TXT", "moved"}}));
    CHECK(readFolder(*volume, "/sub").empty());
}

// Uses up all free space.
void fill(Volume& volume, uint64_t step)
{
    CHECK_OK(volume.createFolder("/fill"));
    int count = 0;
    for (uint64_t size = uint64_t(1) << 24; size >= step; size /= 2) {
        for (;;) {
            std::unique_ptr<FileWriter> writer;
            const Status created = volume.createFile("/fill/" + std::to_string(count++), size, writer);
            if (created == Status::DiskFull)
                break;

            CHECK_OK(created);
            const std::string zeros(size_t(size), '\0');
            if (writer->write(zeros.data(), uint32_t(size)) != Status::Ok || writer->commit({}, {}) != Status::Ok)
                break;
        }
    }
}

void testFullDrive(const std::string& image)
{
    constexpr int COUNT = 300;
    const std::unique_ptr<Volume> volume = mountImage(std::make_shared<ImageDevice>(image));
    CHECK_OK(volume->createFolder("/old"));
    CHECK_OK(volume->createFolder("/new"));

    std::vector<std::string> names;
    for (int i = 0; i < COUNT; ++i) {
        names.push_back("file " + std::to_string(i));
        writeText(*volume, "/old/" + names.back(), std::string(size_t(400 + i), 'o'));
        writeText(*volume, "/new/" + names.back(), std::string(size_t(300 + i), 'n'));
    }

    fill(*volume, 1);
    const Tree oldBefore = readFolder(*volume, "/old");
    const Tree newBefore = readFolder(*volume, "/new");

    ScriptedListener listener;
    listener.conflictAnswer = ConflictAnswer::ReplaceAll;
    listener.expectedError = Status::DiskFull;
    CHECK_OK(FileOperation(listener).move(select(*volume, "/new", names), *volume, "/old"));

    const Tree oldAfter = readFolder(*volume, "/old");
    const Tree newAfter = readFolder(*volume, "/new");
    for (const std::string& name : names) {
        const bool isMoved = newAfter.count(name) == 0;
        CHECK(isMoved || newAfter.at(name) == newBefore.at(name));
        CHECK(oldAfter.at(name) == (isMoved ? newBefore : oldBefore).at(name));
    }

    CHECK(oldAfter.size() == names.size());
    std::printf("%d files moved, %d refused\n", COUNT - int(newAfter.size()), listener.errors);
}

// The new file has to take over the entry of the old one. FAT needs a larger one for a name with
// upper and lower case, so the new file has to have the old one's spelling.
void testFullDriveAndFolder(const RamDisk& prepared, const std::string& oldName, const std::string& newName)
{
    const std::unique_ptr<Volume> volume = mountImage(prepared.copy());
    CHECK_OK(volume->createFolder("/old"));
    CHECK_OK(volume->createFolder("/new"));
    writeText(*volume, "/old/" + oldName, OLD_TEXT);
    writeText(*volume, "/new/" + newName, NEW_TEXT);
    fill(*volume, 512);

    Status status = Status::Ok;
    for (int i = 0; status == Status::Ok; ++i) {
        std::unique_ptr<FileWriter> writer;
        status = volume->createFile("/old/" + std::to_string(i), 0, writer);
        if (status == Status::Ok)
            CHECK_OK(writer->commit({}, {}));
    }

    CHECK_STATUS(Status::DiskFull, status);

    ScriptedListener listener;
    listener.conflictAnswer = ConflictAnswer::Replace;
    CHECK_OK(FileOperation(listener).move(select(*volume, "/new", {newName}), *volume, "/old"));
    CHECK(readFolder(*volume, "/old").at(oldName) == NEW_TEXT);
    CHECK(readFolder(*volume, "/new").empty());
}

// The free space consists of single clusters. A file as large as all of them only fits if there are enough
// unused records for the list, which depends on the number of files. The old one is too small to help.
void testScatteredSpace(const std::string& image)
{
    const std::shared_ptr<RamDisk> prepared = loadImage(image);
    int refused = 0;
    for (int fileCount = 0; fileCount < 16; ++fileCount) {
        const std::unique_ptr<Volume> volume = mountImage(prepared->copy());
        for (int i = 0; i < fileCount; ++i)
            writeText(*volume, "/empty " + std::to_string(i), "");

        writeText(*volume, "/game.bin", "old");
        const std::string newText(size_t(querySpace(*volume).freeBytes), 'n');

        const std::unique_ptr<Volume> source = mountImage(prepared->copy());
        writeText(*source, "/game.bin", newText);
        PatientListener listener(0);
        CHECK_OK(FileOperation(listener).copy(select(*source, "/", {"game.bin"}), *volume, "/"));

        const std::string text = readTree(*volume).at("/game.bin");
        CHECK(text == (listener.errors > 0 ? "old" : newText));
        refused += listener.errors;
    }

    std::printf("refused %d times\n", refused);
    CHECK(refused > 0);
}

// NTFS wants a reserve for large files here, because it could not take all of the change back.
void testLargeDrive(const std::string& image)
{
    const std::unique_ptr<Volume> volume = mountImage(std::make_shared<ImageDevice>(image));
    CHECK_OK(volume->createFolder("/new"));
    const std::string oldText(10000000, 'o');
    const std::string newText(10000000, 'n');

    writeText(*volume, "/game.bin", oldText);
    writeText(*volume, "/new/game.bin", newText);
    writeText(*volume, "/spare.bin", std::string(200000, 's'));
    fill(*volume, 4096);
    CHECK(volume->spaceNeededFor(oldText.size()) > oldText.size());

    ScriptedListener listener;
    listener.conflictAnswer = ConflictAnswer::Replace;
    listener.expectedError = Status::DiskFull;
    listener.acceptsLowSpace = true;

    const std::unique_ptr<Volume> source = mountImage(
        std::make_shared<ImageDevice>(image)); // reads what is on the disk by now
    CHECK_OK(volume->settle());
    CHECK_OK(FileOperation(listener).copy(select(*source, "/new", {"game.bin"}), *volume, "/"));
    CHECK(listener.errors == 1);
    CHECK(readText(*volume, "/game.bin") == oldText);

    CHECK_OK(volume->remove("/spare.bin"));
    CHECK_OK(FileOperation(listener).copy(select(*source, "/new", {"game.bin"}), *volume, "/"));
    CHECK(listener.errors == 1);
    CHECK(readText(*volume, "/game.bin") == newText);
}

} // namespace

int main(int argumentCount, char** arguments)
{
    CHECK(argumentCount == 3);
    const std::string test = arguments[1];
    const std::string image = arguments[2];
    if (test == "failures") {
        replaceWithFailures(image);
        renameWithFailures(image);
        removeWithFailures(image);
        createFileWithFailures(*loadImage(image));
        createScatteredFileWithFailures(image);
        enlargeFolderWithFailures(image);
        copyTreeWithFailures(image);

        if (mountImage(std::make_shared<ImageDevice>(image))->fileSystemName() == std::string("FAT16"))
            copyAcrossTableSectors(image);
    } else if (test == "growing-folder")
        growFolderWithFailures(image, "/folder");
    else if (test == "growing-broken-folder")
        growBrokenExfatFolder(image);
    else if (test == "growing-root")
        growFolderWithFailures(image, path::ROOT);
    else if (test == "full-folder")
        testFullFolder(image);
    else if (test == "full-drive")
        testFullDrive(image);
    else if (test == "full-both") {
        testFullDriveAndFolder(*loadImage(image), "Game.bin", "game.bin");
        testFullDriveAndFolder(*loadImage(image), "game.bin", "Game.bin");
    } else if (test == "scattered")
        testScatteredSpace(image);
    else if (test == "large-drive")
        testLargeDrive(image);
    else
        return 1;

    std::printf("ok: %s\n", test.c_str());
}
