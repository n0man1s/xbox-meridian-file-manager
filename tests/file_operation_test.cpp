// SPDX-License-Identifier: GPL-3.0-or-later
//
// Copies, moves and deletes folder trees between two freshly formatted images.
//
// usage: file_operation_test [--removed-drive] <image with FAT, exFAT or NTFS> <image with FATX>
//
// The test of a drive that is pulled out is separate, because it can leave clusters behind that belong to no file.

#include "forwarding_volume.h"
#include "image_device.h"
#include "operation_support.h"
#include "volume_support.h"

#include <set>

namespace {

// Reads the first part of a file and then fails.
class BreakingReader final : public FileReader {
public:
    explicit BreakingReader(std::unique_ptr<FileReader> reader) : reader_(std::move(reader)) {}

    uint64_t size() const override { return reader_->size(); }

    Status read(void* buffer, uint32_t capacity, uint32_t& bytesRead) override
    {
        bytesRead = 0;
        if (wasUsed_)
            return Status::IoError;

        wasUsed_ = true;
        return reader_->read(buffer, capacity, bytesRead);
    }

private:
    std::unique_ptr<FileReader> reader_;
    bool wasUsed_ = false;
};

// A volume with some of the things that happen on real drives.
class TroubledVolume final : public ForwardingVolume {
public:
    using ForwardingVolume::ForwardingVolume;

    using Paths = std::set<std::string>;
    Paths criticalFiles;
    Paths links; // folders that only Windows can open
    Paths unreadableFolders;
    Paths unreadableFiles;
    Paths partlyReadableFiles;
    Paths unremovableFiles;
    Status removalError = Status::AccessDenied; // of these
    Paths unrenamableFiles;
    std::string breakingFile;        // makes the drive unwritable when it is created
    uint64_t freeBytes = 1u << 30;   // if there is less than on the real volume

    Status checkWritable() const override { return isBroken_ ? Status::IoError : volume_.checkWritable(); }

    const char* criticalReason(const std::string& path) override
    {
        return criticalFiles.count(path) > 0 ? "critical" : nullptr;
    }

    Status querySpace(SpaceInfo& space) override
    {
        const Status status = volume_.querySpace(space);
        space.freeBytes = std::min(space.freeBytes, freeBytes);
        return status;
    }

    Status list(const std::string& folder, std::vector<Entry>& entries) override
    {
        entries.clear();

        if (unreadableFolders.count(folder))
            return Status::IoError;

        return links.count(folder) ? Status::WindowsOnly : volume_.list(folder, entries);
    }

    Status openFile(const std::string& path, std::unique_ptr<FileReader>& reader) override
    {
        if (unreadableFiles.count(path))
            return Status::AccessDenied;

        const Status status = volume_.openFile(path, reader);
        if (partlyReadableFiles.count(path))
            reader = std::make_unique<BreakingReader>(std::move(reader));

        return status;
    }

    Status createFile(const std::string& path, uint64_t expectedSize, std::unique_ptr<FileWriter>& writer) override
    {
        isBroken_ |= path == breakingFile;
        if (isBroken_)
            return Status::IoError;

        return expectedSize > freeBytes ? Status::DiskFull : volume_.createFile(path, expectedSize, writer);
    }

    Status remove(const std::string& path) override
    {
        if (unremovableFiles.count(path))
            return removalError;

        Entry entry;
        (void)volume_.stat(path, entry);

        const Status status = volume_.remove(path);
        if (status == Status::Ok)
            freeBytes += entry.allocatedBytes;

        return status;
    }

    Status rename(const std::string& from, const std::string& to) override
    {
        return unrenamableFiles.count(from) ? Status::IoError : volume_.rename(from, to);
    }

private:
    bool isBroken_ = false;
};

// Builds /games with two folders, some files and a read-only one.
void createSample(Volume& volume)
{
    CHECK_OK(volume.createFolder("/games"));
    CHECK_OK(volume.createFolder("/games/halo"));
    CHECK_OK(volume.createFolder("/games/empty"));
    writeText(volume, "/games/readme.txt", "read me");
    writeText(volume, "/games/halo/default.xbe", std::string(300000, 'h'));

    Attributes readOnly;
    readOnly.readOnly = true;
    writeText(volume, "/games/halo/protected.bin", "protected", readOnly);
}

const Tree SAMPLE = {
    {"/games/", ""},
    {"/games/empty/", ""},
    {"/games/halo/", ""},
    {"/games/halo/default.xbe", std::string(300000, 'h')},
    {"/games/halo/protected.bin", "protected"},
    {"/games/readme.txt", "read me"},
};

void testCopyAndMoveBetweenVolumes(Volume& a, Volume& b)
{
    createSample(a);
    ScriptedListener listener;

    CHECK_OK(FileOperation(listener).copy(select(a, "/", {"games"}), b, "/"));
    CHECK(readTree(a) == SAMPLE && readTree(b) == SAMPLE);
    CHECK(listener.lastProgress.bytesDone == 300016 && listener.lastProgress.itemsTotal == 6);

    Entry entry;
    CHECK_OK(b.stat("/games/halo/protected.bin", entry));
    CHECK(entry.attributes.readOnly && entry.modified.year == 2004 && entry.modified.hour == 12);

    removeEverything(a);
    CHECK_OK(FileOperation(listener).move(select(b, "/", {"games"}), a, "/"));
    CHECK(readTree(a) == SAMPLE && readTree(b).empty());
    CHECK(listener.conflicts == 0 && listener.errors == 0 && listener.spaceQuestions == 0);

    removeEverything(a);
}

void testConflicts(Volume& a, Volume& b)
{
    createSample(a);
    CHECK_OK(b.createFolder("/games"));
    CHECK_OK(b.createFolder("/games/HALO"));
    writeText(b, "/games/readme.txt", "older");
    writeText(b, "/games/halo/PROTECTED.BIN", "older too");
    writeText(b, "/games/halo/extra", "stays");

    ScriptedListener listener;
    listener.conflictAnswer = ConflictAnswer::Skip;
    CHECK_OK(FileOperation(listener).copy(select(a, "/", {"games"}), b, "/"));
    CHECK(listener.conflicts == 2);
    CHECK(listener.lastProgress.bytesCopied == 300000
          && listener.lastProgress.bytesDone > 300000); // skipped files are done, too
    CHECK(readTree(b)["/games/readme.txt"] == "older" && readTree(b)["/games/HALO/PROTECTED.BIN"] == "older too");

    // Items that were skipped must survive a move, together with their folders.
    listener = {};
    listener.conflictAnswer = ConflictAnswer::SkipAll;
    writeText(a, "/games/new.txt", "new");
    CHECK_OK(FileOperation(listener).move(select(a, "/", {"games"}), b, "/"));
    CHECK(listener.conflicts == 1);

    Tree left = SAMPLE;
    left.erase("/games/empty/");
    CHECK(readTree(a) == left);
    CHECK(readTree(b)["/games/new.txt"] == "new");

    listener = {};
    listener.conflictAnswer = ConflictAnswer::ReplaceAll;
    CHECK_OK(FileOperation(listener).copy(select(a, "/", {"games"}), b, "/"));
    CHECK(listener.conflicts == 1);
    CHECK(readTree(b)["/games/readme.txt"] == "read me" && readTree(b)["/games/HALO/protected.bin"] == "protected");
    CHECK(readTree(b)["/games/HALO/extra"] == "stays");

    listener = {};
    listener.conflictAnswer = ConflictAnswer::Cancel;
    CHECK_STATUS(Status::Canceled, FileOperation(listener).copy(select(a, "/", {"games"}), b, "/"));

    // A folder cannot replace a file. That is an error rather than a conflict.
    listener = {};
    listener.expectedError = Status::AlreadyExists;
    writeText(a, "/clash", "file");
    CHECK_OK(b.createFolder("/clash"));

    CHECK_OK(FileOperation(listener).copy(select(a, "/", {"clash"}), b, "/"));
    CHECK_OK(FileOperation(listener).copy(select(b, "/", {"clash"}), a, "/"));
    CHECK(listener.errors == 2 && readTree(a)["/clash"] == "file");

    removeEverything(a);
    removeEverything(b);
}

// "Replace all" must not go for files that the console needs, unless it was the answer to a question about one.
void testCriticalConflicts(Volume& a, Volume& b)
{
    for (const char* name : {"/1.bin", "/2.bin", "/3.xbe", "/4.xbe", "/5.bin"}) {
        writeText(a, name, "new");
        writeText(b, name, "old");
    }

    const Tree before = readTree(b);
    TroubledVolume target(b);
    target.criticalFiles = {"/3.xbe", "/4.xbe"};
    const auto selectAll = [&a] { return select(a, "/", {"1.bin", "2.bin", "3.xbe", "4.xbe", "5.bin"}); };

    ScriptedListener listener;
    listener.conflictAnswer = ConflictAnswer::Skip;
    listener.criticalAnswer = ConflictAnswer::Skip;
    CHECK_OK(FileOperation(listener).copy(selectAll(), target, "/"));
    CHECK(listener.conflicts == 3 && listener.criticalConflicts == 2 && readTree(b) == before);

    listener = {};
    listener.conflictAnswer = ConflictAnswer::ReplaceAll;
    listener.criticalAnswer = ConflictAnswer::Skip;
    CHECK_OK(FileOperation(listener).copy(selectAll(), target, "/"));
    CHECK(listener.conflicts == 1 && listener.criticalConflicts == 2);
    CHECK(readTree(b)
          == Tree({{"/1.bin", "new"}, {"/2.bin", "new"}, {"/3.xbe", "old"}, {"/4.xbe", "old"}, {"/5.bin", "new"}}));

    // Keeping all critical files does not stop the others from being replaced.
    for (const char* name : {"/1.bin", "/2.bin", "/5.bin"}) {
        CHECK_OK(a.remove(name));
        writeText(a, name, "newer");
    }

    listener = {};
    listener.conflictAnswer = ConflictAnswer::ReplaceAll;
    listener.criticalAnswer = ConflictAnswer::SkipAll;
    CHECK_OK(FileOperation(listener).copy(selectAll(), target, "/"));
    CHECK(listener.conflicts == 1 && listener.criticalConflicts == 1);
    CHECK(
        readTree(b)
        == Tree({{"/1.bin", "newer"}, {"/2.bin", "newer"}, {"/3.xbe", "old"}, {"/4.xbe", "old"}, {"/5.bin", "newer"}}));

    // Keeping all of the others keeps the critical ones, too.
    listener = {};
    listener.conflictAnswer = ConflictAnswer::SkipAll;
    CHECK_OK(FileOperation(listener).copy(selectAll(), target, "/"));
    CHECK(listener.conflicts == 1 && listener.criticalConflicts == 0);

    listener = {};
    listener.conflictAnswer = ConflictAnswer::Replace;
    listener.criticalAnswer = ConflictAnswer::ReplaceAll;
    CHECK_OK(FileOperation(listener).copy(selectAll(), target, "/"));
    CHECK(listener.conflicts == 2 && listener.criticalConflicts == 1);
    CHECK(readTree(b) == readTree(a));

    removeEverything(a);
    removeEverything(b);
}

void testWithinOneVolume(Volume& volume)
{
    createSample(volume);
    CHECK_OK(volume.createFolder("/target"));
    CHECK_OK(volume.createFolder("/target/games"));
    writeText(volume, "/target/games/kept.txt", "kept");
    writeText(volume, "/target/games/readme.txt", "older");

    ScriptedListener listener;
    CHECK_STATUS(Status::SameFolder, FileOperation(listener).copy(select(volume, "/", {"games"}), volume, "/"));

    listener.expectedError = Status::IntoItself;
    CHECK_OK(FileOperation(listener).copy(select(volume, "/", {"games"}), volume, "/games/halo"));
    CHECK_OK(FileOperation(listener).move(select(volume, "/", {"games"}), volume, "/games"));
    CHECK(listener.errors == 2);

    // The move has to merge with the folder that is already there.
    listener.conflictAnswer = ConflictAnswer::Replace;
    CHECK_OK(FileOperation(listener).move(select(volume, "/", {"games"}), volume, "/target"));
    CHECK(listener.conflicts == 1);

    Tree expected = {{"/target/", ""}, {"/target/games/kept.txt", "kept"}};
    for (const auto& [path, text] : SAMPLE)
        expected["/target" + path] = text;

    CHECK(readTree(volume) == expected);

    CHECK_OK(FileOperation(listener).copy(select(volume, "/target", {"games"}), volume, "/"));
    CHECK(readTree(volume).size() == expected.size() * 2 - 1);

    removeEverything(volume);
}

// Spelling a path differently must not get around the checks that protect a file or folder from itself.
void testOtherSpelling(Volume& volume)
{
    CHECK_OK(volume.createFolder("/\u00C9"));
    CHECK_OK(volume.createFolder("/\u00C9/sub"));
    writeText(volume, "/\u00C9/save.dat", "saved");
    const Tree before = readTree(volume);

    ScriptedListener listener;
    listener.conflictAnswer = ConflictAnswer::Replace;
    const Selection file = select(volume, "/\u00E9", {"save.dat"});
    CHECK_STATUS(Status::SameFolder, FileOperation(listener).copy(file, volume, "/\u00C9"));
    CHECK_STATUS(Status::SameFolder, FileOperation(listener).move(file, volume, "/\u00C9"));

    listener.expectedError = Status::IntoItself;
    const Selection folder = select(volume, "/", {"\u00E9"});
    CHECK_OK(FileOperation(listener).copy(folder, volume, "/\u00C9/sub"));
    CHECK_OK(FileOperation(listener).move(folder, volume, "/\u00C9/sub"));
    CHECK(listener.errors == 2 && listener.conflicts == 0 && readTree(volume) == before);

    removeEverything(volume);
}

// FAT allows more in a name than FATX does.
void testNameAdaptation(Volume& fat, Volume& fatx)
{
    const std::string longStem(60, 'n');
    const std::string shortStem(38, 'n');

    writeText(fat, "/" + longStem + "1.txt", "first");
    writeText(fat, "/" + longStem + "2.txt", "second");
    writeText(fat, "/a+b=c;d.txt", "symbols");
    writeText(fat, "/a_b_c_d.txt", "underscores");
    writeText(fat, "/日本.txt", "kanji");

    std::vector<Entry> entries;
    CHECK_OK(fat.list("/", entries));

    ScriptedListener listener;
    CHECK_OK(FileOperation(listener).copy({fat, "/", entries}, fatx, "/"));

    const Tree expected = {
        {"/" + shortStem + ".txt", "first"},
        {"/" + shortStem.substr(4) + " (2).txt", "second"},
        {"/a_b_c_d.txt", "symbols"},
        {"/a_b_c_d (2).txt", "underscores"},
        {"/__.txt", "kanji"},
    };
    CHECK(readTree(fatx) == expected && listener.conflicts == 0);

    removeEverything(fat);
    removeEverything(fatx);

    // Two names on FATX, but the same one on FAT.
    writeText(fatx, "/\u00C9.txt", "first");
    writeText(fatx, "/\u00E9.txt", "second");
    CHECK_OK(FileOperation(listener).move(select(fatx, "/", {"\u00C9.txt", "\u00E9.txt"}), fat, "/"));
    CHECK(readTree(fatx).empty() && listener.conflicts == 0);
    CHECK(readTree(fat) == Tree({{"/\u00C9.txt", "first"}, {"/\u00E9 (2).txt", "second"}}));

    removeEverything(fat);
}

void testCanceling(Volume& a, Volume& b)
{
    createSample(a);
    for (int reports = 1; reports < 8; ++reports) {
        ScriptedListener listener;
        listener.cancelAfterReports = reports;
        CHECK_STATUS(Status::Canceled, FileOperation(listener).copy(select(a, "/", {"games"}), b, "/"));
        CHECK(readTree(b)["/games/halo/default.xbe"].size() % 300000 == 0); // all of it or nothing
        removeEverything(b);
    }

    CHECK(readTree(a) == SAMPLE);

    removeEverything(a);
}

void testLackOfSpace(Volume& a, Volume& b)
{
    const uint64_t fillerBytes = querySpace(b).freeBytes - 200000;
    std::unique_ptr<FileWriter> filler;
    CHECK_OK(b.createFile("/filler", fillerBytes, filler));

    const std::string block(100000, 'f');
    for (uint64_t left = fillerBytes; left > 0;) {
        const uint32_t size = uint32_t(std::min<uint64_t>(left, block.size()));
        CHECK_OK(filler->write(block.data(), size));
        left -= size;
    }

    CHECK_OK(filler->commit({}, {}));

    createSample(a);
    ScriptedListener listener;
    CHECK_STATUS(Status::Canceled, FileOperation(listener).copy(select(a, "/", {"games"}), b, "/"));
    CHECK(listener.spaceQuestions == 1);

    listener.acceptsLowSpace = true;
    listener.expectedError = Status::DiskFull;
    CHECK_OK(FileOperation(listener).copy(select(a, "/", {"games"}), b, "/"));
    CHECK(listener.errors == 1 && readTree(b)["/games/readme.txt"] == "read me");

    removeEverything(a);
    removeEverything(b);
}

// Whatever goes wrong while a file is replaced, the old or the new one has to be there afterwards.
void testInterruptedReplacements(Volume& a, Volume& b)
{
    writeText(a, "/game.bin", std::string(300000, 'n'));
    writeText(b, "/game.bin", "older");
    const Tree before = readTree(b);
    const Tree after = readTree(a);

    TroubledVolume source(a);
    TroubledVolume target(b);
    ScriptedListener listener;
    listener.conflictAnswer = ConflictAnswer::Replace;
    listener.expectedError = Status::IoError;

    // The new file cannot be read to its end.
    source.partlyReadableFiles = {"/game.bin"};
    CHECK_OK(FileOperation(listener).copy(select(source, "/", {"game.bin"}), target, "/"));
    CHECK(listener.errors == 1 && readTree(b) == before);
    source.partlyReadableFiles.clear();

    // The old file cannot be removed. If it may be damaged now, the new one stays, too.
    target.unremovableFiles = {"/game.bin"};
    listener.expectedError = Status::AccessDenied;
    CHECK_OK(FileOperation(listener).copy(select(source, "/", {"game.bin"}), target, "/"));
    CHECK(listener.errors == 2 && readTree(b) == before);

    target.removalError = listener.expectedError = Status::IoError;
    CHECK_OK(FileOperation(listener).copy(select(source, "/", {"game.bin"}), target, "/"));
    CHECK(listener.errors == 3);
    CHECK(readTree(b) == Tree({{"/game.bin", "older"}, {"/game (2).bin", std::string(300000, 'n')}}));
    CHECK_OK(b.remove("/game (2).bin"));
    target.unremovableFiles.clear();

    // The new file cannot take the old one's name. Moving must not remove the source then.
    target.unrenamableFiles = {"/game (2).bin"};
    CHECK_OK(FileOperation(listener).move(select(source, "/", {"game.bin"}), target, "/"));
    CHECK(listener.errors == 4 && readTree(a) == after);
    CHECK(readTree(b) == Tree({{"/game (2).bin", std::string(300000, 'n')}}));
    target.unrenamableFiles.clear();

    // The user cancels at any time. The other file has a name that is needed in between.
    writeText(b, "/game.bin", "older");
    const Tree complete = {{"/game.bin", std::string(300000, 'n')}, {"/game (2).bin", std::string(300000, 'n')}};

    Status status = Status::Canceled;
    for (int reports = 1; status == Status::Canceled; ++reports) {
        const Tree tree = readTree(b);
        CHECK(tree == complete || (tree.size() == 2 && tree.at("/game.bin") == "older"));
        listener.cancelAfterReports = reports;
        status = FileOperation(listener).copy(select(source, "/", {"game.bin"}), target, "/");
    }

    CHECK_OK(status);
    CHECK(readTree(b) == complete);

    removeEverything(a);
    removeEverything(b);
}

// The old file must not be lost for a new one that cannot take its place.
void testImpossibleReplacements(Volume& a, Volume& b)
{
    createSample(a);
    CHECK_OK(b.createFolder("/halo"));
    writeText(b, "/halo/default.xbe", "older");
    writeText(b, "/halo/protected.bin", "older too");

    TroubledVolume source(a);
    source.unreadableFiles = {"/games/halo/protected.bin"};
    TroubledVolume target(b);

    ScriptedListener listener;
    listener.conflictAnswer = ConflictAnswer::ReplaceAll;
    listener.expectedError = Status::AccessDenied;
    CHECK_OK(FileOperation(listener).copy(select(source, "/games/halo", {"protected.bin"}), target, "/halo"));
    CHECK(listener.errors == 1 && listener.conflicts == 1 && readTree(b)["/halo/protected.bin"] == "older too");

    listener = {};
    listener.conflictAnswer = ConflictAnswer::ReplaceAll;
    listener.acceptsLowSpace = true;
    listener.expectedError = Status::DiskFull;

    Entry oldFile;
    CHECK_OK(b.stat("/halo/default.xbe", oldFile));
    target.freeBytes = 300000 - oldFile.allocatedBytes - 1; // together with the old file, one byte less than needed
    CHECK_OK(FileOperation(listener).copy(select(source, "/games/halo", {"default.xbe"}), target, "/halo"));
    CHECK(listener.errors == 1 && readTree(b)["/halo/default.xbe"] == "older");

    ++target.freeBytes;
    CHECK_OK(FileOperation(listener).copy(select(source, "/games/halo", {"default.xbe"}), target, "/halo"));
    CHECK(listener.errors == 1 && readTree(b)["/halo/default.xbe"].size() == 300000 && readTree(b).size() == 3);

    removeEverything(a);
    removeEverything(b);
}

// Things that cannot be read or removed must neither end the operation nor count twice.
void testUnusableItems(Volume& a, Volume& b)
{
    createSample(a);
    TroubledVolume source(a);
    source.unreadableFolders = {"/games/empty"};
    source.unremovableFiles = {"/games/halo/default.xbe"};
    source.removalError = Status::IoError;

    Selection selection = select(source, "/", {"games"});
    ScriptedListener listener;
    listener.expectedError = Status::IoError;

    Measurement measurement;
    CHECK_STATUS(Status::IoError, FileOperation(listener).measure(selection, measurement));
    CHECK(listener.errors == 0);

    selection.items[0].size = 300016; // as after "Calculate size"
    CHECK_OK(FileOperation(listener).move(selection, b, "/"));
    CHECK(listener.errors == 2);
    CHECK(listener.lastProgress.bytesDone <= 300016);

    Tree copied = SAMPLE;
    copied.erase("/games/empty/");
    CHECK(readTree(b) == copied);
    CHECK(readTree(a)
          == Tree({{"/games/", ""},
                   {"/games/empty/", ""},
                   {"/games/halo/", ""},
                   {"/games/halo/default.xbe", std::string(300000, 'h')}}));

    removeEverything(a);
    removeEverything(b);
}

// Other systems allow names that the libraries list but cannot find. Such a file stays, and the user has to know.
void testUnknownName(Volume& a)
{
    writeText(a, "/name.", "");
    TroubledVolume volume(a);
    volume.unremovableFiles = {"/name."};
    volume.removalError = Status::NotFound;

    ScriptedListener listener;
    listener.expectedError = Status::NotFound;
    CHECK_OK(FileOperation(listener).remove(select(volume, "/", {"name."})));
    CHECK(listener.errors == 1);

    removeEverything(a);
}

// Links count as empty folders, except that they cannot be copied.
void testLinks(Volume& a, Volume& b)
{
    createSample(a);
    CHECK_OK(a.createFolder("/games/halo/link"));
    TroubledVolume source(a);
    source.links = {"/games/halo/link"};

    ScriptedListener listener;
    Measurement measurement;
    CHECK_OK(FileOperation(listener).measure(select(source, "/", {"games"}), measurement));
    CHECK(measurement.folders == 4 && measurement.files == 3 && measurement.bytes == 300016);

    listener.expectedError = Status::WindowsOnly;
    CHECK_OK(FileOperation(listener).copy(select(source, "/", {"games"}), b, "/"));
    CHECK(listener.errors == 1 && readTree(b) == SAMPLE);

    removeEverything(source);
    removeEverything(b);
}

// A drive that has become unwritable is always reported, even if the user has canceled because of that.
void testBrokenDrive(Volume& a, Volume& b)
{
    createSample(a);
    TroubledVolume target(b);
    target.breakingFile = "/games/readme.txt";

    ScriptedListener listener;
    listener.expectedError = Status::IoError;
    listener.errorAnswer = ErrorAnswer::Cancel;
    CHECK_STATUS(Status::IoError, FileOperation(listener).copy(select(a, "/", {"games"}), target, "/"));
    CHECK(listener.errors == 1);

    removeEverything(a);
    removeEverything(b);
}

void testRemovedDrive(Volume& a, Volume& b, ImageDevice& deviceOfB)
{
    createSample(a);
    ScriptedListener listener;

    deviceOfB.failAfter(12, Status::DeviceRemoved); // must end the operation without a question
    CHECK_STATUS(Status::DeviceRemoved, FileOperation(listener).move(select(a, "/", {"games"}), b, "/"));
    deviceOfB.stopFailing();
    CHECK(readTree(a)["/games/halo/default.xbe"].size() == 300000);
}

} // namespace

int main(int argumentCount, char** arguments)
{
    const bool isAboutRemovedDrive = argumentCount == 4 && std::string(arguments[1]) == "--removed-drive";
    CHECK(argumentCount == 3 || isAboutRemovedDrive);

    const auto fatDevice = std::make_shared<ImageDevice>(arguments[argumentCount - 2]);
    const auto fatxDevice = std::make_shared<ImageDevice>(arguments[argumentCount - 1]);
    const std::unique_ptr<Volume> fat = mountImage(fatDevice);
    const std::unique_ptr<Volume> fatx = mountImage(fatxDevice);

    if (isAboutRemovedDrive) {
        testRemovedDrive(*fat, *fatx, *fatxDevice);
        return 0;
    }

    testCopyAndMoveBetweenVolumes(*fat, *fatx);
    testCopyAndMoveBetweenVolumes(*fatx, *fat);
    testConflicts(*fat, *fatx);
    testConflicts(*fatx, *fat);
    testCriticalConflicts(*fat, *fatx);
    testWithinOneVolume(*fat);
    testWithinOneVolume(*fatx);
    testOtherSpelling(*fat);
    testNameAdaptation(*fat, *fatx);
    testCanceling(*fat, *fatx);
    testCanceling(*fatx, *fat);
    testLackOfSpace(*fat, *fatx);
    testLackOfSpace(*fatx, *fat);
    testInterruptedReplacements(*fat, *fatx);
    testInterruptedReplacements(*fatx, *fat);
    testImpossibleReplacements(*fat, *fatx);
    testImpossibleReplacements(*fatx, *fat);
    testUnusableItems(*fat, *fatx);
    testUnusableItems(*fatx, *fat);
    testUnknownName(*fatx);
    testLinks(*fat, *fatx);
    testBrokenDrive(*fatx, *fat);

    std::printf("ok\n");
}
