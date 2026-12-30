// SPDX-License-Identifier: GPL-3.0-or-later
//
// Reads and saves files as the text editor does. Whatever happens, either the old or the new contents
// have to be on the drive, complete, and the user has to be told where.
//
// usage: text_file_test <image>              all of the following on a freshly formatted image
//        text_file_test full-drive <image>   on a drive without free space

#include "core/text_file.h"
#include "forwarding_volume.h"
#include "image_device.h"
#include "operation_support.h"
#include "ram_disk.h"
#include "volume_support.h"

#include <algorithm>

namespace {

const std::string PATH = "/folder/cerbios.ini";
const std::string NEW_FILE_PATH = "/folder/cerbios (2).ini"; // until it replaces the old one
const std::string OLD_TEXT = "AVCheck = True\r\nLedRing = GGGG\r\n";
const std::string NEW_TEXT = "AVCheck = False\r\nLedRing = RRRR\r\n" + std::string(30000, ';') + "\r\n";
const std::string OTHER_TEXT(100000, 'x');
constexpr uint32_t MAX_BYTES = 100000;

bool has(Volume& volume, const std::string& path, const std::string& text)
{
    std::string contents;
    return TextFile(volume, path).load(MAX_BYTES, contents) == Status::Ok && contents == text;
}

Attributes attributesOfFile(Volume& volume)
{
    Entry entry;
    CHECK_OK(volume.stat(PATH, entry));
    return entry.attributes;
}

void loadAndSave(Volume& volume)
{
    CHECK_OK(volume.createFolder("/folder"));
    Attributes attributes;
    attributes.readOnly = true;
    attributes.hidden = true;
    writeText(volume, PATH, OLD_TEXT, attributes);

    writeText(volume, "/folder/empty.txt", "");
    writeText(volume, NEW_FILE_PATH, "something else");

    TextFile file(volume, PATH);
    std::string contents = "is replaced";
    CHECK_STATUS(Status::FileTooLarge, file.load(uint32_t(OLD_TEXT.size()) - 1, contents));
    CHECK_OK(file.load(uint32_t(OLD_TEXT.size()), contents));
    CHECK(contents == OLD_TEXT);

    CHECK(has(volume, "/folder/empty.txt", ""));
    CHECK_STATUS(Status::NotFound, TextFile(volume, "/folder/missing.txt").load(MAX_BYTES, contents));

    for (const std::string& text : {NEW_TEXT, std::string(), OLD_TEXT}) {
        CHECK_OK(file.save(text));
        CHECK(file.strandedPath().empty());

        Tree tree = readTree(volume);
        tree.erase("/a+b.ini");
        CHECK(tree
              == Tree({{"/folder/", ""}, {PATH, text}, {"/folder/empty.txt", ""}, {NEW_FILE_PATH, "something else"}}));

        CHECK(attributesOfFile(volume) == attributes);
        Entry entry;
        CHECK_OK(volume.stat(PATH, entry));
        CHECK(entry.modified.year == currentDateTime().year);
    }

    CHECK_OK(volume.remove(NEW_FILE_PATH));

    // Saving puts the entry of the new file behind these, into another sector than that of the old one.
    for (int i = 0; i < 40; ++i)
        writeText(volume, "/folder/other file " + std::to_string(i), "");

    // A name from another program, which run.sh puts on the FATX image. This one could not create it.
    if (volume.fileSystemName() == std::string("FATX")) {
        TextFile foreign(volume, "/a+b.ini");
        CHECK_OK(foreign.load(MAX_BYTES, contents));
        CHECK_STATUS(Status::InvalidName, foreign.checkWritable());

        const Tree before = readTree(volume);
        CHECK_STATUS(Status::InvalidName, foreign.save(NEW_TEXT));
        CHECK(readTree(volume) == before);
    }
}

// The kernel of the Xbox does not remove a file that is in use.
class VolumeInUse final : public ForwardingVolume {
public:
    using ForwardingVolume::ForwardingVolume;

    Status remove(const std::string& path) override
    {
        return path == PATH ? Status::AccessDenied : ForwardingVolume::remove(path);
    }
};

void saveFileInUse(Volume& volume)
{
    VolumeInUse volumeInUse(volume);
    TextFile file(volumeInUse, PATH);
    std::string contents;
    CHECK_OK(file.load(MAX_BYTES, contents));

    const Attributes attributes = attributesOfFile(volume);
    const Tree before = readTree(volume);
    CHECK_STATUS(Status::AccessDenied, file.save(NEW_TEXT));
    CHECK(file.strandedPath().empty() && readTree(volume) == before && attributesOfFile(volume) == attributes);
}

// Saves again and again until it works. The drive is pulled out during the first attempts, after as many requests as
// `removals` says, and plugged in again. The user goes on editing in between. Returns how often it was pulled out in
// time.
int saveWithRemovals(const RamDisk& prepared, const std::vector<uint64_t>& removals)
{
    std::shared_ptr<RamDisk> disk = prepared.copy();
    std::unique_ptr<Volume> volume = mountImage(disk);
    const size_t oldCount = readTree(*volume).size();
    const Attributes attributes = attributesOfFile(*volume);

    TextFile file(*volume, PATH);
    std::string contents;
    CHECK_OK(file.load(MAX_BYTES, contents));

    std::string text = NEW_TEXT;
    int count = 0;
    for (const uint64_t request : removals) {
        disk->failAt(request, Status::DeviceRemoved);
        const Status status = file.save(text);
        if (firstError(status, volume->settle()) == Status::Ok)
            return count;

        ++count;
        text += "\nFrontLed = RRRR";
        CHECK_STATUS(Status::DeviceRemoved, file.save(text)); // tried before the drive is back

        disk = disk->copy();
        std::unique_ptr<Volume> back = mountImage(disk);
        const Status continued = file.continueOn(*back);

        if (!back->isWritable()) // NTFS refuses all changes until it is repaired
            return count;

        CHECK_OK(continued);
        volume = std::move(back);
    }

    CHECK_OK(file.save(text));
    CHECK_OK(file.continueOn(*volume)); // may be pulled out again after that

    writeText(*volume, "/other.txt", OTHER_TEXT);
    CHECK(has(*volume, PATH, text) && attributesOfFile(*volume) == attributes);
    CHECK(readTree(*volume).size() == oldCount + 1); // Nothing else is left.
    return count;
}

// Every request may be the last one, and also every one while saving is repeated.
void saveAfterRemovals(const std::string& image)
{
    const std::shared_ptr<RamDisk> prepared = loadImage(image);
    for (uint64_t first = 0; saveWithRemovals(*prepared, {first}) == 1; ++first) {
        for (uint64_t second = 0; saveWithRemovals(*prepared, {first, second}) == 2; ++second) {}
    }
}

// The drive is pulled out while the file is saved, and what comes back has other files. None of them may get lost.
void saveAfterOtherChanges(const std::string& image)
{
    const std::shared_ptr<RamDisk> prepared = loadImage(image);
    // NTFS refuses all changes until it is repaired.
    const bool isNtfs = mountImage(prepared->copy())->fileSystemName() == std::string("NTFS");
    const std::string otherTexts[] = {"LedRing = OOOO", std::string(NEW_TEXT.size(), 'o')};

    int strandedCount = 0;
    int unfinishedCount = 0;
    int renamedCount = 0;
    for (uint64_t request = 0;; ++request) {
        const std::shared_ptr<RamDisk> disk = prepared->copy();
        const std::unique_ptr<Volume> volume = mountImage(disk);
        TextFile file(*volume, PATH);
        std::string contents;
        CHECK_OK(file.load(MAX_BYTES, contents));

        disk->failAt(request, Status::DeviceRemoved);
        if (file.save(NEW_TEXT) == Status::Ok)
            break;

        // Another drive, without the file or with another one of this name, is left alone.
        const std::unique_ptr<Volume> other = mountImage(prepared->copy());
        const auto isLeftAlone = [&] {
            const Tree before = readTree(*other);
            CHECK_STATUS(Status::FileChanged, file.continueOn(*other));
            CHECK_STATUS(Status::DeviceRemoved, file.save(NEW_TEXT));
            return readTree(*other) == before;
        };

        CHECK_OK(other->removeAnyway(PATH));
        CHECK(isLeftAlone());

        const std::string strandedPath = file.strandedPath();
        strandedCount += !strandedPath.empty();

        for (const std::string& text : otherTexts) {
            writeText(*other, NEW_FILE_PATH, text);
            CHECK(isLeftAlone());
            writeText(*other, PATH, text);
            CHECK(isLeftAlone());
            CHECK_OK(other->remove(NEW_FILE_PATH));
            CHECK(isLeftAlone());
            CHECK_OK(other->remove(PATH));
        }

        const std::unique_ptr<Volume> back = mountImage(disk->copy());
        if (isNtfs)
            continue;

        // The user has put a file of their own where the new one was, or where it would have been.
        Entry newFile;
        const bool hasOldFile = has(*back, PATH, OLD_TEXT);
        const bool hasNewFile = back->stat(NEW_FILE_PATH, newFile) == Status::Ok;
        for (const std::string& text : otherTexts) {
            if (!hasOldFile)
                break;

            unfinishedCount += hasNewFile;
            const std::unique_ptr<Volume> changed = mountImage(disk->copy());
            if (hasNewFile)
                CHECK_OK(changed->removeAnyway(NEW_FILE_PATH));

            writeText(*changed, NEW_FILE_PATH, text);
            TextFile sameFile = file;
            CHECK_OK(sameFile.continueOn(*changed));
            CHECK_OK(sameFile.save(NEW_TEXT));
            CHECK(has(*changed, PATH, NEW_TEXT) && has(*changed, NEW_FILE_PATH, text));
        }

        // Only the new file is left, and the user has given it the right name.
        Entry oldFile;
        if (back->stat(PATH, oldFile) == Status::NotFound) {
            ++renamedCount;
            CHECK(strandedPath == NEW_FILE_PATH);
            CHECK_OK(back->rename(NEW_FILE_PATH, PATH));
            CHECK_OK(file.continueOn(*back));
            CHECK_OK(file.save(OTHER_TEXT));
            CHECK(has(*back, PATH, OTHER_TEXT));
        }
    }

    std::printf("%d times with a stranded and %d times with an unfinished file, %d times renamed\n", strandedCount,
                unfinishedCount, renamedCount);
    CHECK(strandedCount > 0 && (isNtfs || (unfinishedCount > 0 && renamedCount > 0)));
}

// Returns false if everything was over before the first of the failing requests came.
bool saveWithFailure(const RamDisk& prepared, uint64_t failingRequest, int failures, bool isRepeated)
{
    const std::shared_ptr<RamDisk> disk = prepared.copy();
    std::unique_ptr<Volume> volume = mountImage(disk);
    TextFile file(*volume, PATH);
    std::string contents;
    CHECK_OK(file.load(MAX_BYTES, contents));

    const Attributes attributes = attributesOfFile(*volume);
    const size_t oldCount = readTree(*volume).size();

    const auto save = [&] {
        const Status status = file.save(NEW_TEXT);
        return firstError(status, volume->settle()) == Status::Ok;
    };

    disk->failAt(failingRequest, Status::IoError, uint64_t(failures));
    bool isSaved = save();
    const bool hasFailed = disk->hasFailed();
    disk->stopFailing();

    if (!isSaved && !file.strandedPath().empty() && failures == 1) // after several, nobody knows
        CHECK(has(*volume, file.strandedPath(), NEW_TEXT));

    if (!isSaved && isRepeated) {
        isSaved = save();
        CHECK(isSaved || !volume->isWritable()); // NTFS refuses all changes after some failures
    }

    const std::string strandedPath = file.strandedPath();
    if (isSaved) // Nothing else is left.
        CHECK(strandedPath.empty() && attributesOfFile(*volume) == attributes && readTree(*volume).size() == oldCount);

    if (volume->isWritable()) // must not get a place on the disk that still belongs to one of the texts
        writeText(*volume, "/other.txt", OTHER_TEXT);

    volume = mountImage(disk);
    const bool isInPlace = has(*volume, PATH, NEW_TEXT);
    const bool isStranded = !strandedPath.empty() && has(*volume, strandedPath, NEW_TEXT);
    CHECK(isSaved ? isInPlace : isInPlace || isStranded || has(*volume, PATH, OLD_TEXT));
    return hasFailed;
}

void saveWithFailures(const std::string& image)
{
    const std::shared_ptr<RamDisk> disk = loadImage(image);
    for (int failures = 1; failures <= 3; ++failures) {
        for (const bool isRepeated : {false, true}) {
            uint64_t request = 0;
            while (saveWithFailure(*disk, request, failures, isRepeated))
                ++request;

            std::printf("%llu requests\n", static_cast<unsigned long long>(request));
            CHECK(request > 5);
        }
    }
}

// The console is switched off after each of the writes.
void saveWithoutPower(const std::string& image, const std::string& text)
{
    const std::shared_ptr<RamDisk> disk = loadImage(image);
    const std::shared_ptr<RamDisk> interrupted = disk->copy();

    {
        const std::unique_ptr<Volume> volume = mountImage(disk);
        CHECK_OK(TextFile(*volume, PATH).save(text));
        CHECK_OK(volume->settle());
    }

    for (const RamDisk::Write& write : disk->writes()) {
        CHECK_OK(interrupted->repeat(write));
        const std::unique_ptr<Volume> volume = mountImage(interrupted->copy());
        CHECK(has(*volume, PATH, OLD_TEXT) || has(*volume, PATH, text) || has(*volume, NEW_FILE_PATH, text));

        std::string found;
        const bool isReadable = TextFile(*volume, PATH).load(MAX_BYTES, found) == Status::Ok;
        CHECK(!isReadable || found == OLD_TEXT || found == text); // never a part of it
    }

    std::printf("%u writes for %u bytes\n", unsigned(disk->writes().size()), unsigned(text.size()));
}

void saveWithoutPower(const std::string& image)
{
    for (const std::string& text : {std::string(), OLD_TEXT, NEW_TEXT})
        saveWithoutPower(image, text);

    // NTFS keeps small contents in the record of the file. There may be no room for a second name then.
    const bool isNtfs = mountImage(std::make_shared<ImageDevice>(image))->fileSystemName() == std::string("NTFS");
    for (size_t size = 300; isNtfs && size < 800; size += 8)
        saveWithoutPower(image, std::string(size, ';'));
}

// There is no room for the new text beside the old one.
void saveOnFullDrive(Volume& volume)
{
    writeText(volume, "/cerbios.ini", OLD_TEXT);
    const uint64_t freeBytes = querySpace(volume).freeBytes;
    const std::string piece(4 * 1024 * 1024, 'f');
    for (int number = 0;; ++number) {
        std::unique_ptr<FileWriter> writer;
        const std::string path = "/filler" + std::to_string(number);

        uint64_t size = std::min<uint64_t>(piece.size(), freeBytes);
        Status status = Status::DiskFull;
        for (; status == Status::DiskFull && size > 0; size /= 2) {
            status = volume.createFile(path, size, writer);
            if (status == Status::Ok)
                status = writer->write(piece.data(), uint32_t(size));

            if (status == Status::Ok)
                status = writer->commit({}, {});

            writer.reset();
        }

        if (status == Status::DiskFull)
            break;

        CHECK_OK(status);
    }

    const Tree before = readTree(volume);
    TextFile file(volume, "/cerbios.ini");
    CHECK_STATUS(Status::DiskFull, file.save(NEW_TEXT));
    CHECK(file.strandedPath().empty() && readTree(volume) == before);

    CHECK_OK(volume.remove("/filler0"));
    CHECK_OK(file.save(NEW_TEXT));
    CHECK(has(volume, "/cerbios.ini", NEW_TEXT));
}

} // namespace

int main(int argumentCount, char** arguments)
{
    CHECK(argumentCount == 2 || argumentCount == 3);
    const bool isForFullDrive = argumentCount == 3;
    const std::string image = arguments[argumentCount - 1];
    {
        const std::unique_ptr<Volume> volume = mountImage(std::make_shared<ImageDevice>(image));
        if (isForFullDrive) {
            saveOnFullDrive(*volume);
        } else {
            loadAndSave(*volume);
            saveFileInUse(*volume);
        }

        CHECK_OK(volume->settle());
    }

    if (!isForFullDrive) {
        saveWithFailures(image);
        saveWithoutPower(image);
        saveAfterRemovals(image);
        saveAfterOtherChanges(image);
    }

    std::printf("passed\n");
}
