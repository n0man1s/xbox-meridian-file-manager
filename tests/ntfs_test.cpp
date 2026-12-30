// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests what is special about NTFS: volumes that are not in order, disks that
// fail at the worst moment, and things that only exist on NTFS.
//
// usage: ntfs_test unfinished <image>         a volume that Windows has not finished with
//        ntfs_test log <image> <log>          logs every write for check_ntfs.py --every-step
//        ntfs_test log-full <image> <log>     the same while the volume runs out of space
//        ntfs_test failures <image> <folder>  saves the images that are left behind by failing disks
//        ntfs_test failing-removals <image>   removes things that are not in memory while the disk fails
//        ntfs_test special <image>            things that run.sh has prepared and that only NTFS has
//        ntfs_test streams <image>            renames files that also have contents with a name
//        ntfs_test random <image> <seed>      thousands of changes in no particular order
//        ntfs_test random-full <image> <seed> the same on a volume too small for all of it, in many folders
//        ntfs_test full <image>               changes files with several names when no space is left
//        ntfs_test fragments <image>          a large file in thousands of small gaps
//        ntfs_test scattered <image>          files for which there is hardly enough space, in single clusters
//        ntfs_test distant <image>            the same, but there is much more space further behind
//        ntfs_test pieces <image>             a file in so many pieces that the list of them takes much space

#include "check.h"
#include "core/path.h"
#include "image_device.h"
#include "ram_disk.h"
#include "volume_support.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <thread>

namespace {

using Bytes = std::vector<uint8_t>;

const DateTime STAMP = {2005, 11, 22, 21, 34, 56};

std::unique_ptr<Volume> mountNtfs(const std::shared_ptr<BlockDevice>& device)
{
    std::unique_ptr<Volume> volume = mountImage(device);
    CHECK(volume->fileSystemName() == std::string("NTFS"));
    return volume;
}

Status writeFile(Volume& volume, const std::string& path, const Bytes& data)
{
    std::unique_ptr<FileWriter> writer;
    if (const Status status = volume.createFile(path, data.size(), writer); status != Status::Ok)
        return status;
    if (const Status status = writer->write(data.data(), uint32_t(data.size())); status != Status::Ok)
        return status;

    return writer->commit(STAMP, {});
}

Status readFile(Volume& volume, const std::string& path, Bytes& data)
{
    std::unique_ptr<FileReader> reader;
    if (const Status status = volume.openFile(path, reader); status != Status::Ok)
        return status;

    data.resize(size_t(reader->size()) + 1);
    uint32_t count = 0;
    const Status status = reader->read(data.data(), uint32_t(data.size()), count);
    data.resize(count);
    return status;
}

std::vector<std::string> namesIn(Volume& volume, const std::string& folder)
{
    std::vector<Entry> entries;
    CHECK_OK(volume.list(folder, entries));

    std::vector<std::string> names;
    for (const Entry& entry : entries)
        names.push_back(entry.name);

    return names;
}

// ---- A volume that Windows has not finished with ----------------------------

void testUnfinishedVolume(const std::string& image)
{
    const auto device = std::make_shared<ImageDevice>(image);
    const std::unique_ptr<Volume> volume = mountNtfs(device);
    CHECK_STATUS(Status::NotEjected, volume->checkWritable());

    Bytes data;
    CHECK_OK(readFile(*volume, "/folder/kept.txt", data));
    CHECK(std::string(data.begin(), data.end()) == "kept\n");
    CHECK((namesIn(*volume, "/folder") == std::vector<std::string>{"kept.txt"}));

    CHECK_STATUS(Status::NotEjected, volume->createFolder("/new"));
    CHECK_STATUS(Status::NotEjected, writeFile(*volume, "/new.txt", Bytes(10)));
    CHECK_STATUS(Status::NotEjected, volume->rename("/folder/kept.txt", "/kept.txt"));
    CHECK_STATUS(Status::NotEjected, volume->setAttributes("/folder/kept.txt", {}));
    CHECK_STATUS(Status::NotEjected, volume->remove("/folder/kept.txt"));
    CHECK_OK(volume->settle());
}

// ---- Disks that fail --------------------------------------------------------

// One change of every kind. Returns whether all of them were possible.
bool changeEverything(Volume& volume)
{
    const auto pathOf = [](int i) { return "/folder/one of many files " + std::to_string(i); };
    const std::vector<std::function<Status()>> changes = {
        [&] { return volume.createFolder("/new"); },
        [&] { return writeFile(volume, "/new/empty", {}); },
        [&] { return writeFile(volume, "/new/small", Bytes(300, 1)); },
        [&] { // Into the record of some of these files, the contents fit, but not a second name as well.
            for (size_t size = 300; size < 700; size += 50) {
                if (const Status status = writeFile(volume, "/new/old name", Bytes(size, 5)); status != Status::Ok)
                    return status;
                if (const Status status = volume.rename("/new/old name", "/new/" + std::to_string(size));
                    status != Status::Ok)
                    return status;
            }

            return Status::Ok;
        },
        [&] { return writeFile(volume, "/folder/large", Bytes(700000, 2)); },
        [&] {
            for (int i = 0; i < 40; ++i) {
                if (const Status status = writeFile(volume, pathOf(i), Bytes(size_t(i) * 40, 3)); status != Status::Ok)
                    return status;
            }

            return Status::Ok;
        },
        [&] { return volume.rename("/folder/large", "/folder/renamed"); },
        [&] { return volume.rename("/folder/renamed", "/new/moved"); },
        [&] { return volume.rename("/new", "/folder/new"); },
        [&] { return volume.setAttributes("/folder/new/small", {true, true, false}); },
        [&] { return volume.settle(); },
        [&] { return volume.remove("/folder/new/moved"); },
        [&] {
            for (int i = 0; i < 40; i += 2) {
                if (const Status status = volume.remove(pathOf(i)); status != Status::Ok)
                    return status;
            }

            return Status::Ok;
        },
        [&] {
            std::unique_ptr<FileWriter> unfinished;
            const Status status = volume.createFile("/folder/unfinished", 90000, unfinished);
            return status == Status::Ok ? unfinished->write(Bytes(50000).data(), 50000) : status;
        },
        [&] {
            std::unique_ptr<FileReader> reader; // stays open even if the change is taken back
            const Status status = volume.openFile("/folder/kept.txt", reader);
            return status == Status::Ok ? writeFile(volume, "/folder/copy", Bytes(90000, 4)) : status;
        },
    };

    bool isComplete = true;
    for (const auto& change : changes)
        isComplete &= change() == Status::Ok;

    isComplete &= volume.settle() == Status::Ok && volume.isWritable();
    return isComplete;
}

void saveLog(const RamDisk& disk, const std::string& logName)
{
    std::ofstream log(logName, std::ios::binary);
    for (const RamDisk::Write& write : disk.writes()) {
        const uint64_t header[] = {write.position, write.data.size()};
        log.write(reinterpret_cast<const char*>(header), sizeof header);
        log.write(reinterpret_cast<const char*>(write.data.data()), std::streamsize(write.data.size()));
    }

    std::printf("%zu writes, %llu requests\n", disk.writes().size(),
                static_cast<unsigned long long>(disk.requestCount()));
}

void logChanges(const std::string& image, const std::string& logName)
{
    const std::shared_ptr<RamDisk> disk = loadImage(image);
    const std::unique_ptr<Volume> volume = mountNtfs(disk);
    CHECK(disk->writes().empty());
    CHECK(changeEverything(*volume));
    saveLog(*disk, logName);
}

// Lets every single request fail. Whatever happens, it must be possible to mount the
// volume, and it must either be in order or marked for a check by Windows. Nothing
// that could not be written may go unnoticed.
void testFailures(const std::string& image, const std::string& folder)
{
    const std::shared_ptr<RamDisk> disk = loadImage(image);
    std::set<Bytes> unmarkedImages;
    for (const Status error : {Status::IoError, Status::DeviceRemoved}) {
        int marked = 0;
        int unmarked = 0;
        int unreadable = 0; // while Windows has not repaired the volume
        for (uint64_t request = 0;; ++request) {
            std::unique_ptr<Volume> volume = mountNtfs(disk);
            Bytes before;
            CHECK_OK(readFile(*volume, "/folder/kept.txt", before));

            disk->failAt(request, error);
            const bool isComplete = changeEverything(*volume);
            volume.reset();

            const bool hasFailed = disk->hasFailed();
            CHECK(isComplete || hasFailed);
            CHECK(!isComplete || !disk->hasFailedToChange());

            disk->stopFailing();
            volume = mountNtfs(disk);
            Bytes after;
            const Status status = readFile(*volume, "/folder/kept.txt", after);

            if (volume->isWritable()) {
                ++unmarked;
                unmarkedImages.insert(disk->contents());
                CHECK_OK(status);
            } else {
                ++marked;
                unreadable += status != Status::Ok;
            }

            CHECK(status != Status::Ok || after == before);

            volume.reset();
            disk->startOver();

            if (!hasFailed)
                break;
        }

        std::printf("%s: %d times marked, %d times not, %d times a folder was unreadable\n", describe(error), marked,
                    unmarked, unreadable);
        CHECK(marked > 50 && unreadable < 5);
    }

    int number = 0;
    for (const Bytes& contents : unmarkedImages) {
        std::ofstream file(folder + "/" + std::to_string(number++) + ".img", std::ios::binary);
        file.write(reinterpret_cast<const char*>(contents.data()), std::streamsize(contents.size()));
    }

    std::printf("%d different images without a mark\n", number);
}

// Renames every file on the disk, once for each write that is the last one before the drive is pulled out.
void testStreams(const std::string& image)
{
    const std::shared_ptr<RamDisk> prepared = loadImage(image);
    const std::unique_ptr<Volume> result = mountNtfs(std::make_shared<ImageDevice>(image));
    for (const std::string& name : namesIn(*result, "/")) {
        const std::string oldPath = "/" + name;
        Bytes contents;
        CHECK_OK(readFile(*result, oldPath, contents));
        for (const std::string& newPath :
             {"/new " + name, "/a name of forty characters as they are ........ " + name}) {
            const std::shared_ptr<RamDisk> disk = prepared->copy();
            {
                const std::unique_ptr<Volume> volume = mountNtfs(disk);
                CHECK_OK(volume->rename(oldPath, newPath));
                CHECK_OK(volume->settle());
            }

            const std::shared_ptr<RamDisk> interrupted = prepared->copy();
            for (const RamDisk::Write& write : disk->writes()) {
                CHECK_OK(interrupted->repeat(write));
                const std::unique_ptr<Volume> volume = mountNtfs(interrupted->copy());
                Bytes found;
                const bool isReadable = readFile(*volume, oldPath, found) == Status::Ok
                                     || readFile(*volume, newPath, found) == Status::Ok;
                CHECK(isReadable && found == contents);
            }
        }

        CHECK_OK(result->rename(oldPath, "/new " + name));
    }

    CHECK_OK(result->settle());
}

// Everything about these files has to be read first, and each request fails once. The address
// sanitizer notices if the library loses track of something then.
void testFailingRemovals(const std::string& image)
{
    const std::shared_ptr<RamDisk> preparedDisk = loadImage(image);
    {
        const std::unique_ptr<Volume> volume = mountNtfs(preparedDisk);
        for (int i = 0; i < 600; ++i)
            CHECK_OK(writeFile(*volume, "/folder/file " + std::to_string(i), Bytes(1000, 1)));

        for (int i = 0; i < 600; i += 2)
            CHECK_OK(volume->remove("/folder/file " + std::to_string(i)));

        CHECK_OK(writeFile(*volume, "/folder/in pieces", Bytes(400000, 2)));
        CHECK_OK(writeFile(*volume, "/in the root", Bytes(5000, 3)));
        CHECK_OK(volume->settle());
    }

    const auto disk = std::make_shared<RamDisk>(preparedDisk->contents());
    int failures = 0;
    for (const char* path : {"/folder/kept.txt", "/folder/file 301", "/folder/in pieces", "/in the root"}) {
        for (uint64_t request = 0;; ++request) {
            std::unique_ptr<Volume> volume = mountNtfs(disk);
            disk->failAt(request, Status::IoError);
            const Status status = volume->remove(path);
            const bool hasFailed = disk->hasFailed();
            CHECK_STATUS(hasFailed ? Status::IoError : Status::Ok, status);

            disk->stopFailing();
            volume.reset();
            disk->startOver();

            if (!hasFailed)
                break;

            ++failures;
        }
    }

    std::printf("%d failures\n", failures);
}

// ---- Things that only NTFS has ----------------------------------------------

uint64_t allocatedBytes(Volume& volume, const std::string& path)
{
    Entry entry;
    CHECK_OK(volume.stat(path, entry));
    return entry.allocatedBytes;
}

// Linux may give two items names that differ only in their case.
void testSimilarNames(Volume& volume)
{
    CHECK(contains(volume, "/similar", "GAMES") && contains(volume, "/similar", "Games"));
    CHECK(readText(volume, "/similar/GAMES/file") == "upper\n" && readText(volume, "/similar/Games/file") == "mixed\n");
    CHECK_STATUS(Status::AlreadyExists, volume.createFolder("/similar/games"));
    CHECK_STATUS(Status::AlreadyExists, volume.rename("/similar/other", "/similar/games"));

    CHECK_OK(volume.rename("/similar/Games", "/similar/renamed"));
    CHECK(readText(volume, "/SIMILAR/games/FILE") == "upper\n"); // now there is only one candidate
    CHECK(readText(volume, "/similar/renamed/file") == "mixed\n");
}

void testLinks(Volume& volume)
{
    // Two names of the same file.
    CHECK(readText(volume, "/links/first") == "shared\n" && readText(volume, "/links/inner/second") == "shared\n");
    CHECK_OK(volume.remove("/links/first"));
    CHECK(readText(volume, "/links/inner/second") == "shared\n");
    CHECK_OK(volume.rename("/links/inner/second", "/links/third"));
    CHECK(readText(volume, "/links/third") == "shared\n" && namesIn(volume, "/links/inner").empty());

    // Renaming one of two names to the other one would leave a single name, or the same one twice.
    CHECK_OK(volume.checkWritable());
    CHECK_STATUS(Status::AlreadyExists, volume.rename("/links/one of two", "/links/two of two"));
    CHECK_STATUS(Status::AlreadyExists, volume.rename("/links/one of two", "/links/TWO of two"));

    CHECK_OK(volume.rename("/links/one of two", "/links/ONE of two"));
    CHECK(contains(volume, "/links", "ONE of two") && contains(volume, "/links", "two of two"));
    CHECK(allocatedBytes(volume, "/links/ONE of two") == 0); // removing it takes only the name away
    CHECK_OK(volume.remove("/links/two of two"));
    CHECK(allocatedBytes(volume, "/links/ONE of two") == 4096);

    // A folder that leads to another one. It can be removed, but must never be followed.
    std::vector<Entry> entries;
    CHECK_STATUS(Status::WindowsOnly, volume.list("/links/junction", entries));
    CHECK_STATUS(Status::WindowsOnly, volume.createFolder("/links/junction/new"));
    CHECK_STATUS(Status::WindowsOnly, volume.rename("/links/third", "/links/junction/third"));
    CHECK_OK(volume.checkWritable());
    CHECK_OK(volume.remove("/links/junction"));
}

// Links are only one use of "reparse points".
void testReparsePoints(Volume& volume)
{
    std::unique_ptr<FileReader> reader;
    CHECK_STATUS(Status::WindowsOnly, volume.openFile("/reparse points/file in a cloud", reader));
    CHECK(namesIn(volume, "/reparse points/folder in a cloud").empty());
    CHECK_OK(writeFile(volume, "/reparse points/folder in a cloud/new.txt", Bytes(10)));
    CHECK_OK(volume.rename("/reparse points/file in a cloud", "/reparse points/renamed"));
    CHECK_OK(volume.remove("/reparse points/renamed"));
}

void testUnusualFiles(Volume& volume)
{
    std::string text;
    for (int i = 1; i <= 50000; ++i)
        text += std::to_string(i) + "\n";

    CHECK(readText(volume, "/unusual/compressed/numbers.txt") == text);
    CHECK(readText(volume, "/unusual/sparse.bin") == std::string(5000000, '\0') + "end\n");
    CHECK(readText(volume, "/unusual/streams.txt") == "main\n");

    CHECK(allocatedBytes(volume, "/unusual/compressed/numbers.txt") < text.size() * 3 / 4);
    CHECK(allocatedBytes(volume, "/unusual/sparse.bin") <= 65536);
    CHECK(allocatedBytes(volume, "/unusual/encrypted.txt") == 4096);

    CHECK(readText(volume, "/unusual/emptied.txt").empty());
    CHECK_OK(volume.rename("/unusual/emptied.txt", "/unusual/still empty.txt"));
    CHECK(readText(volume, "/unusual/still empty.txt").empty());

    // Next to compressed files, new ones are still stored as they are.
    CHECK_OK(writeFile(volume, "/unusual/compressed/new.txt", Bytes(text.begin(), text.end())));
    CHECK(readText(volume, "/unusual/compressed/new.txt") == text);

    std::unique_ptr<FileReader> reader;
    CHECK_STATUS(Status::AccessDenied, volume.openFile("/unusual/encrypted.txt", reader));

    // Every one of them can be removed.
    for (const char* path : {"/unusual/compressed/numbers.txt", "/unusual/sparse.bin", "/unusual/streams.txt",
                             "/unusual/encrypted.txt", "/unusual/with object ID.txt", "/unusual/still empty.txt"})
        CHECK_OK(volume.remove(path));
}

// Windows gives long names a short twin for old programs.
void testShortNames(Volume& volume)
{
    CHECK((namesIn(volume, "/short names") == std::vector<std::string>{"a long name one.txt", "a long name two.txt"}));
    CHECK(readText(volume, "/short names/ALONGN~1.TXT") == "one\n");
    CHECK(allocatedBytes(volume, "/short names/a long name two.txt") == 4096); // both names go together

    CHECK_STATUS(Status::AlreadyExists, volume.rename("/short names/a long name one.txt", "/short names/ALONGN~1.TXT"));
    CHECK_OK(volume.rename("/short names/a long name one.txt", "/short names/A long name one.txt"));
    CHECK_OK(volume.rename("/short names/A long name one.txt", "/short names/renamed.txt"));

    CHECK_OK(volume.remove("/short names/a long name two.txt"));
    CHECK((namesIn(volume, "/short names") == std::vector<std::string>{"renamed.txt"}));
    CHECK_STATUS(Status::NotFound, volume.remove("/short names/ALONGN~1.TXT"));
}

// Only a new time is saved, but then in both places: in the folder's record, and in the folder above it.
void testTimeOfFolder(Volume& volume)
{
    CHECK_OK(volume.createFolder("/folder"));

    const auto secondsOf = [&volume] {
        Entry inRecord;
        CHECK_OK(volume.stat("/folder", inRecord));

        std::vector<Entry> entries;
        CHECK_OK(volume.list("/", entries));
        const auto inFolderAbove = std::find_if(entries.begin(), entries.end(),
                                                [](const Entry& e) { return e.name == "folder"; });
        CHECK(inFolderAbove != entries.end() && inFolderAbove->modified.second == inRecord.modified.second);
        return inRecord.modified.second;
    };

    const int before = secondsOf();
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    CHECK_OK(writeFile(volume, "/folder/file", {}));
    CHECK(secondsOf() != before);
}

void testSpecialThings(const std::string& image)
{
    const std::unique_ptr<Volume> volume = mountNtfs(std::make_shared<ImageDevice>(image));
    CHECK_STATUS(Status::AccessDenied, volume->remove("/$MFT"));
    CHECK_STATUS(Status::AccessDenied, volume->rename("/$Bitmap", "/x"));

    testSimilarNames(*volume);
    testLinks(*volume);
    testReparsePoints(*volume);
    testUnusualFiles(*volume);
    testShortNames(*volume);
    testTimeOfFolder(*volume);

    CHECK_OK(volume->settle());
}

// ---- Many changes -----------------------------------------------------------

// Does random things to a volume and to a simple model of it, which must always agree.
class RandomChanges {
public:
    RandomChanges(Volume& volume, unsigned seed, size_t maxFolders)
        : volume_(volume), random_(seed), maxFolders_(maxFolders)
    {}

    void make(int count)
    {
        for (int i = 0; i < count; ++i) {
            switch (upTo(9)) {
            case 0:  createFolder(); break;
            case 1:  rename(); break;
            case 2:
            case 3:
            case 4:  removeFile(); break;
            default: createFile(); break;
            }

            if (i % 8 == 0)
                removeFolder();
        }

        CHECK_OK(volume_.settle());
    }

    void compare(Volume& volume) const
    {
        size_t found = 0;
        for (const std::string& folder : folders_) {
            for (const std::string& name : namesIn(volume, folder)) {
                const std::string path = path::join(folder, name);
                const auto file = files_.find(path);
                if (file == files_.end())
                    CHECK(std::find(folders_.begin(), folders_.end(), path) != folders_.end());
                else
                    CHECK(readText(volume, path) == contentsOf(file->second));

                ++found;
            }
        }

        CHECK(found == files_.size() + folders_.size() - 1);
        std::printf("%zu files in %zu folders, %d times full\n", files_.size(), folders_.size(), fullCount_);
    }

    int fullCount() const { return fullCount_; }

private:
    unsigned upTo(unsigned limit) { return std::uniform_int_distribution<unsigned>(0, limit)(random_); }
    const std::string& anyFolder() { return folders_[upTo(unsigned(folders_.size()) - 1)]; }

    std::string newPath()
    {
        const std::string name = std::to_string(++number_)
                               + std::string(upTo(3) == 0 ? upTo(200) : 5, char('a' + upTo(25)));
        return path::join(anyFolder(), name);
    }

    std::map<std::string, uint32_t>::iterator anyFile()
    {
        return std::next(files_.begin(), upTo(unsigned(files_.size()) - 1));
    }

    static std::string contentsOf(uint32_t size)
    {
        std::string text(size, '\0');
        for (uint32_t i = 0; i < size; ++i)
            text[i] = char(i * 7 + size);

        return text;
    }

    // A full volume must be as if nothing had been tried.
    bool isDone(Status status)
    {
        fullCount_ += status == Status::DiskFull;
        CHECK(status == Status::Ok || status == Status::DiskFull);
        return status == Status::Ok;
    }

    void createFolder()
    {
        if (folders_.size() > maxFolders_)
            return;

        const std::string path = newPath();
        if (isDone(volume_.createFolder(path)))
            folders_.push_back(path);
    }

    void createFile()
    {
        const std::string path = newPath();
        const uint32_t size = upTo(3) == 0 ? upTo(200000) : upTo(1500);
        const std::string text = contentsOf(size);
        if (isDone(writeFile(volume_, path, Bytes(text.begin(), text.end()))))
            files_[path] = size;
    }

    void rename()
    {
        if (files_.empty())
            return;

        const auto file = anyFile();
        const std::string path = newPath();
        if (!isDone(volume_.rename(file->first, path)))
            return;

        files_[path] = file->second;
        files_.erase(file);
    }

    void removeFile()
    {
        if (files_.empty())
            return;

        const auto file = anyFile();
        if (isDone(volume_.remove(file->first)))
            files_.erase(file);
    }

    void removeFolder()
    {
        const std::string path = anyFolder();
        if (path::isRoot(path))
            return;

        if (!namesIn(volume_, path).empty())
            CHECK_STATUS(Status::DirectoryNotEmpty, volume_.remove(path));
        else if (isDone(volume_.remove(path)))
            folders_.erase(std::find(folders_.begin(), folders_.end(), path));
    }

    Volume& volume_;
    std::mt19937 random_;
    size_t maxFolders_;
    int number_ = 0;
    int fullCount_ = 0;
    std::vector<std::string> folders_ = {path::ROOT};
    std::map<std::string, uint32_t> files_; // path to size
};

constexpr size_t FEW_FOLDERS = 12;      // each grows to several index blocks, which are split and joined
constexpr size_t ANY_NUMBER = SIZE_MAX; // hundreds of folders with one index block at most

void testRandomChanges(const std::string& image, unsigned seed, size_t maxFolders)
{
    const auto device = std::make_shared<ImageDevice>(image);
    std::unique_ptr<Volume> volume = mountNtfs(device);
    CHECK((namesIn(*volume, path::ROOT)).empty());

    RandomChanges changes(*volume, seed, maxFolders);
    changes.make(5000);
    changes.compare(*volume);
    CHECK(maxFolders == FEW_FOLDERS || changes.fullCount() > 100);

    const uint64_t freeBefore = querySpace(*volume).freeBytes;
    volume = mountNtfs(device);
    changes.compare(*volume);
    CHECK(querySpace(*volume).freeBytes == freeBefore); // counted again
}

void logRandomChanges(const std::string& image, const std::string& logName)
{
    const std::shared_ptr<RamDisk> disk = loadImage(image);
    const std::unique_ptr<Volume> volume = mountNtfs(disk);

    RandomChanges changes(*volume, 1, ANY_NUMBER);
    changes.make(200);
    CHECK(changes.fullCount() > 10);
    saveLog(*disk, logName);
}

// ---- Not a single free cluster ----------------------------------------------

// Claims all space that is left.
void fillUp(Volume& volume, const std::string& path)
{
    for (uint64_t size = querySpace(volume).freeBytes;; size -= 512) {
        const Status status = writeFile(volume, path, Bytes(size_t(size)));
        if (status == Status::Ok)
            return;

        CHECK_STATUS(Status::DiskFull, status);
    }
}

// Renames, moves and removes files that have several names and whose records are
// nearly full, so that every change needs a further record. It has to work or to
// leave everything as it was.
void testFullVolume(const std::string& image)
{
    std::unique_ptr<Volume> volume = mountNtfs(std::make_shared<ImageDevice>(image));
    CHECK_OK(volume->createFolder("/target"));

    std::map<std::string, std::string> files; // path to contents
    for (const std::string& name : namesIn(*volume, "/files"))
        files["/files/" + name] = readText(*volume, "/files/" + name);

    CHECK(files.size() > 100);

    const std::vector<std::string> unused = namesIn(*volume, "/unused");
    fillUp(*volume, "/filler");

    for (const std::string& name : unused) // leaves free records, but no free clusters
        CHECK_OK(volume->remove("/unused/" + name));

    int doneCount = 0;
    int fullCount = 0;
    const auto isDone = [&doneCount, &fullCount](Status status) {
        CHECK(status == Status::Ok || status == Status::DiskFull);
        ++(status == Status::Ok ? doneCount : fullCount);
        return status == Status::Ok;
    };

    const auto changeNames = [&](const std::function<std::string(const std::string&)>& change) {
        for (auto [path, text] : std::map(files)) {
            const std::string newPath = change(path);
            if (isDone(volume->rename(path, newPath))) {
                files.erase(path);
                files[newPath] = text;
            }
        }

        for (const auto& [path, text] : files)
            CHECK(readText(*volume, path) == text);
    };

    const std::string suffix = " with a much longer name than it had before";
    changeNames([&suffix](const std::string& path) { return path + suffix; });
    changeNames([](const std::string& path) { return "/target/" + path::nameOf(path); });
    changeNames([](const std::string& path) { return path + ".x"; });

    for (auto [path, text] : std::map(files)) {
        if (isDone(volume->remove(path)))
            files.erase(path);
    }

    CHECK_OK(volume->settle());
    std::printf("%d changes done, %d taken back\n", doneCount, fullCount);
    CHECK(doneCount > 50 && fullCount > 50);

    CHECK_OK(volume->remove("/filler"));

    for (const auto& [path, text] : files)
        CHECK_OK(volume->remove(path));

    CHECK_OK(volume->settle());
}

// ---- Fragments --------------------------------------------------------------

void testFragments(const std::string& image)
{
    const auto device = std::make_shared<ImageDevice>(image);
    std::unique_ptr<Volume> volume = mountNtfs(device);
    CHECK_OK(volume->createFolder("/small"));

    const auto pathOf = [](int i) { return "/small/" + std::to_string(i); };
    int count = 0;
    while (writeFile(*volume, pathOf(count), Bytes(4000, 1)) == Status::Ok)
        ++count;

    for (int i = 0; i < count; i += 2)
        CHECK_OK(volume->remove(pathOf(i)));

    Bytes data(size_t(querySpace(*volume).freeBytes / 10 * 9));
    for (size_t i = 0; i < data.size(); ++i)
        data[i] = uint8_t(i / 1000);

    CHECK_OK(writeFile(*volume, "/large", data));
    CHECK_OK(volume->settle());

    volume = mountNtfs(device);
    Bytes stored;
    CHECK_OK(readFile(*volume, "/large", stored));
    CHECK(stored == data);

    CHECK_OK(volume->remove("/large"));
    CHECK_OK(writeFile(*volume, "/large", data));
    CHECK_OK(volume->settle());

    std::printf("%zu bytes in the gaps between %d files\n", data.size(), count / 2);
}

// Returns whether there was room for it.
bool fits(Volume& volume, uint64_t size)
{
    const Status status = writeFile(volume, "/large", Bytes(size_t(size)));
    CHECK_OK(volume.checkWritable());

    if (status == Status::DiskFull)
        return false;

    CHECK_OK(status);
    CHECK_OK(volume.remove("/large"));
    CHECK_OK(volume.settle());
    return true;
}

// Claiming single clusters all over a large volume changes more of the bitmap than the cache can hold,
// so it cannot be taken back. A file must be refused before that if there is no room for its records.
void testScatteredSpace(const std::string& image)
{
    const auto device = std::make_shared<ImageDevice>(image);
    std::unique_ptr<Volume> volume = mountNtfs(device);
    int refusedCount = 0;
    for (int i = 0; i < 100; ++i) {
        CHECK_OK(writeFile(*volume, "/" + std::to_string(i), {})); // at times, this uses the last free record

        for (uint64_t size = querySpace(*volume).freeBytes; !fits(*volume, size); size -= 4096)
            ++refusedCount;
    }

    std::printf("%d times refused\n", refusedCount);
    CHECK(refusedCount > 100);
    CHECK_OK(mountNtfs(device)->checkWritable());
}

// The same if there is a lot of space, but not where the library looks first.
void testDistantSpace(const std::string& image)
{
    const auto device = std::make_shared<ImageDevice>(image);
    for (uint64_t size = 42400000; size < 43000000; size += 100000)
        CHECK(fits(*mountNtfs(device), size)); // mounted anew, because the space must not have been counted before
}

// The records with a list of so many pieces do not fit into the cache either, even if the bitmap does.
void testManyPieces(const std::string& image)
{
    const auto device = std::make_shared<ImageDevice>(image);
    std::unique_ptr<Volume> volume = mountNtfs(device);
    const uint64_t freeBefore = querySpace(*volume).freeBytes;
    for (const uint64_t clustersLeft : {400, 960})
        CHECK(!fits(*volume, freeBefore - clustersLeft * 4096));

    CHECK_OK(volume->checkWritable());
    CHECK_OK(volume->createFolder("/still possible"));
    CHECK(fits(*volume, freeBefore - 1200 * 4096));
    CHECK_OK(volume->settle());
    CHECK_OK(mountNtfs(device)->checkWritable());
}

} // namespace

int main(int argumentCount, char** arguments)
{
    CHECK(argumentCount >= 3);
    const std::string test = arguments[1];
    const std::string image = arguments[2];
    if (test == "unfinished")
        testUnfinishedVolume(image);
    else if (test == "log")
        logChanges(image, arguments[3]);
    else if (test == "log-full")
        logRandomChanges(image, arguments[3]);
    else if (test == "failures")
        testFailures(image, arguments[3]);
    else if (test == "failing-removals")
        testFailingRemovals(image);
    else if (test == "special")
        testSpecialThings(image);
    else if (test == "streams")
        testStreams(image);
    else if (test == "random")
        testRandomChanges(image, unsigned(std::atoi(arguments[3])), FEW_FOLDERS);
    else if (test == "random-full")
        testRandomChanges(image, unsigned(std::atoi(arguments[3])), ANY_NUMBER);
    else if (test == "full")
        testFullVolume(image);
    else if (test == "fragments")
        testFragments(image);
    else if (test == "scattered")
        testScatteredSpace(image);
    else if (test == "distant")
        testDistantSpace(image);
    else if (test == "pieces")
        testManyPieces(image);
    else
        return 1;

    std::printf("ok: %s\n", test.c_str());
}
