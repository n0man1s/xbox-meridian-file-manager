// SPDX-License-Identifier: GPL-3.0-or-later
//
// Puts one mounted disk image through every operation of the Volume interface.
// tests/run.sh repeats this for each file system and afterwards lets
// independent tools check the same images.
//
// usage: volume_test <image> <expected file system> [sector size]
//        volume_test --failures <image> [sector size]
//        volume_test --last-cluster <image> [sector size]

#include "check.h"
#include "core/path.h"
#include "image_device.h"
#include "volume_support.h"

#include <algorithm>
#include <cstring>

namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint32_t BUFFER_BYTES = 256 * 1024; // the size that copying uses
const DateTime STAMP = {2005, 11, 22, 21, 34, 56};

Bytes makePattern(size_t size, uint32_t seed)
{
    Bytes data(size);
    uint32_t state = seed * 2654435761u + 1;
    for (uint8_t& byte : data) {
        state = state * 1664525 + 1013904223;
        byte = uint8_t(state >> 24);
    }

    return data;
}

Status writeFile(Volume& volume, const std::string& path, const Bytes& data, const Attributes& attributes = {},
                 uint32_t step = BUFFER_BYTES)
{
    std::unique_ptr<FileWriter> writer;
    if (const Status status = volume.createFile(path, data.size(), writer); status != Status::Ok)
        return status;

    for (size_t position = 0; position < data.size(); position += step) {
        const uint32_t size = uint32_t(std::min<size_t>(step, data.size() - position));
        if (const Status status = writer->write(&data[position], size); status != Status::Ok)
            return status;
    }

    return writer->commit(STAMP, attributes);
}

Bytes readFile(Volume& volume, const std::string& path, uint32_t step = BUFFER_BYTES)
{
    std::unique_ptr<FileReader> reader;
    CHECK_OK(volume.openFile(path, reader));

    Bytes data;
    Bytes buffer(step);
    for (;;) {
        uint32_t count = 0;
        CHECK_OK(reader->read(buffer.data(), step, count));
        if (count == 0)
            return data;

        data.insert(data.end(), buffer.begin(), buffer.begin() + count);
    }
}

uint64_t freeBytes(Volume& volume)
{
    const SpaceInfo space = querySpace(volume);
    CHECK(space.freeBytes <= space.totalBytes && space.totalBytes > 0);
    return space.freeBytes;
}

// NTFS keeps a table of all files, which never shrinks again.
bool isFreedAgain(Volume& volume, uint64_t freeBefore)
{
    const uint64_t tolerance = std::strcmp(volume.fileSystemName(), "NTFS") == 0 ? 256 * 1024 : 0;
    return freeBytes(volume) + tolerance >= freeBefore;
}

void testFilesOfManySizes(Volume& volume)
{
    CHECK_OK(volume.createFolder("/sizes"));
    const size_t sizes[] = {0, 1, 511, 512, 513, 4095, 4096, 4097, 16383, 16384, 16385, 65536, 131072, 131073, 1048583};
    for (const size_t size : sizes) {
        const std::string path = "/sizes/" + std::to_string(size) + ".bin";
        const Bytes data = makePattern(size, uint32_t(size));
        CHECK_OK(writeFile(volume, path, data));
        CHECK(readFile(volume, path) == data);
        CHECK(readFile(volume, path, 1000) == data);

        Entry entry;
        CHECK_OK(volume.stat(path, entry));
        CHECK(entry.size == size && !entry.isFolder);

        const bool isInRecord = entry.allocatedBytes == 0; // small files on NTFS
        CHECK(isInRecord ? size <= 1024
                         : entry.allocatedBytes >= size && entry.allocatedBytes < size + 2 * 1024 * 1024 + 1);

        CHECK(entry.modified.year == STAMP.year && entry.modified.month == STAMP.month
              && entry.modified.day == STAMP.day);
        CHECK(entry.modified.hour == STAMP.hour && entry.modified.minute == STAMP.minute
              && entry.modified.second == STAMP.second);
    }

    // Writing in uneven pieces must give the same file.
    const Bytes data = makePattern(200001, 7);
    CHECK_OK(writeFile(volume, "/sizes/uneven.bin", data, {}, 7001));
    CHECK(readFile(volume, "/sizes/uneven.bin") == data);
}

void testNames(Volume& volume)
{
    CHECK_OK(volume.createFolder("/names"));
    const NameRules& rules = volume.nameRules();
    std::vector<std::string> names = {"plain.txt",
                                      "Two Words.TXT",
                                      ".hidden",
                                      "no-extension",
                                      "a.b.c.d",
                                      "Ünïcödé é.txt",
                                      std::string(rules.maxLength - 4, 'x') + ".end"};
    if (rules.characterSet == CharacterSet::Unicode)
        names.push_back("日本語 ファイル 🎮.txt");
    else
        CHECK_STATUS(Status::InvalidName, volume.createFolder("/names/日本語"));

    for (const std::string& name : names) {
        CHECK(isLegalName(name, rules));
        CHECK_OK(writeFile(volume, path::join("/names", name), makePattern(100, 1)));
        CHECK(contains(volume, "/names", name));
        CHECK(readFile(volume, path::join("/names", name)).size() == 100);
    }

    CHECK_STATUS(Status::InvalidName, writeFile(volume, "/names/bad:name", {}));
    CHECK_STATUS(Status::InvalidName, volume.createFolder("/names/" + std::string(rules.maxLength + 1, 'x')));
    CHECK_STATUS(Status::InvalidName, volume.createFolder("/names/" + std::string(1000, 'x')));
    CHECK_STATUS(Status::InvalidName, volume.rename("/names/plain.txt", "/" + std::string(1000, 'x')));

    CHECK_STATUS(Status::AlreadyExists, writeFile(volume, "/names/PLAIN.TXT", {}));
    CHECK_STATUS(Status::AlreadyExists, volume.createFolder("/names/plain.txt"));
    CHECK_STATUS(Status::NotFound, writeFile(volume, "/missing/file", {}));

    // A name with a letter that FATX cannot store must not find an item with the replacement character there.
    Entry entry;
    CHECK_OK(volume.createFolder("/names/_"));
    CHECK_STATUS(Status::NotFound, volume.stat("/names/Ж", entry));

    // A file is no folder.
    CHECK_STATUS(Status::NotFound, writeFile(volume, "/names/plain.txt/file", {}));
    CHECK_STATUS(Status::NotFound, volume.createFolder("/names/plain.txt/folder"));
    CHECK_STATUS(Status::NotFound, volume.rename("/names/.hidden", "/names/plain.txt/file"));
}

void testRename(Volume& volume)
{
    CHECK_OK(volume.createFolder("/rename"));
    CHECK_OK(volume.createFolder("/rename/inner"));
    const Bytes data = makePattern(70000, 3);
    CHECK_OK(writeFile(volume, "/rename/one.bin", data));
    CHECK_OK(writeFile(volume, "/rename/other.bin", {}));

    CHECK_OK(volume.rename("/rename/one.bin", "/rename/a much longer name than before.bin"));
    CHECK(!contains(volume, "/rename", "one.bin"));
    CHECK_OK(volume.rename("/rename/a much longer name than before.bin", "/rename/two.bin"));
    CHECK_OK(volume.rename("/rename/two.bin", "/rename/TWO.bin")); // only the case changes
    CHECK(contains(volume, "/rename", "TWO.bin") && !contains(volume, "/rename", "two.bin"));

    CHECK_STATUS(Status::AlreadyExists, volume.rename("/rename/TWO.bin", "/rename/other.bin"));
    CHECK_STATUS(Status::NotFound, volume.rename("/rename/gone", "/rename/gone2"));
    CHECK_STATUS(Status::InvalidName, volume.rename("/rename/TWO.bin", "/rename/a?b"));

    CHECK_OK(volume.rename("/rename/TWO.bin", "/rename/inner/moved.bin"));
    CHECK(!contains(volume, "/rename", "TWO.bin"));
    CHECK(readFile(volume, "/rename/inner/moved.bin") == data);

    CHECK_STATUS(Status::IntoItself, volume.rename("/rename/inner", "/rename/inner/deeper"));
    CHECK_OK(volume.rename("/rename/inner", "/moved folder"));
    CHECK(readFile(volume, "/moved folder/moved.bin") == data);

    std::unique_ptr<FileReader> reader;
    CHECK_STATUS(Status::NotFound, volume.openFile("/rename/inner/moved.bin", reader));
}

void testRemoveAndAttributes(Volume& volume)
{
    const uint64_t freeBefore = freeBytes(volume);
    CHECK_OK(volume.createFolder("/remove"));
    CHECK_OK(writeFile(volume, "/remove/file", makePattern(300000, 5)));
    CHECK(freeBytes(volume) <= freeBefore - 300000);
    CHECK_STATUS(Status::DirectoryNotEmpty, volume.remove("/remove"));

    Attributes readOnly;
    readOnly.readOnly = true;
    CHECK_OK(volume.setAttributes("/remove/file", readOnly));

    Entry entry;
    CHECK_OK(volume.stat("/remove/file", entry));
    CHECK(entry.attributes == readOnly);

    CHECK_STATUS(Status::AccessDenied, volume.remove("/remove/file"));
    CHECK_OK(volume.setAttributes("/remove/file", {}));

    CHECK_OK(volume.remove("/remove/file"));
    CHECK_STATUS(Status::NotFound, volume.remove("/remove/file"));
    CHECK_OK(volume.remove("/remove"));
    CHECK(isFreedAgain(volume, freeBefore));

    Attributes hidden;
    hidden.hidden = true;
    hidden.system = true;

    CHECK_OK(writeFile(volume, "/hidden.sys", makePattern(10, 1), hidden));
    CHECK_OK(volume.stat("/hidden.sys", entry));
    CHECK(entry.attributes == hidden);
}

void testUnfinishedFilesDisappear(Volume& volume)
{
    const uint64_t freeBefore = freeBytes(volume);
    {
        std::unique_ptr<FileWriter> writer;
        CHECK_OK(volume.createFile("/unfinished", 500000, writer));
        const Bytes data = makePattern(100000, 9);
        CHECK_OK(writer->write(data.data(), uint32_t(data.size())));
    }

    CHECK(!contains(volume, "/", "unfinished"));
    CHECK(isFreedAgain(volume, freeBefore));
}

// Looking through a large folder must not read it from the drive again for each file.
void testFolderWithManyEntries(Volume& volume, const ImageDevice& device)
{
    constexpr int COUNT = 700; // several clusters worth of entries
    CHECK_OK(volume.createFolder("/many"));
    const auto pathOf = [](int i) { return "/many/entry number " + std::to_string(i) + ".txt"; };
    for (int i = 0; i < COUNT; ++i)
        CHECK_OK(writeFile(volume, pathOf(i), makePattern(size_t(i), uint32_t(i))));

    const uint64_t requestsBefore = device.requestCount();
    CHECK_OK(writeFile(volume, "/many/last", makePattern(5000, 1)));
    CHECK_OK(volume.remove("/many/last"));
    const uint64_t requests = device.requestCount() - requestsBefore;
    std::printf("%llu requests for a file in a large folder\n", static_cast<unsigned long long>(requests));
    CHECK(requests < 40);

    std::vector<Entry> entries;
    CHECK_OK(volume.list("/many", entries));
    CHECK(entries.size() == COUNT);

    for (int i = 0; i < COUNT; i += 2)
        CHECK_OK(volume.remove(pathOf(i)));

    for (int i = 0; i < COUNT; i += 4)
        CHECK_OK(writeFile(volume, pathOf(i), makePattern(size_t(i) + 1, uint32_t(i)))); // reuses freed slots

    CHECK_OK(volume.list("/many", entries));
    CHECK(entries.size() == COUNT / 2 + COUNT / 4);

    for (int i = 1; i < COUNT; i += 2)
        CHECK(readFile(volume, pathOf(i)) == makePattern(size_t(i), uint32_t(i)));
}

void testFullDrive(Volume& volume)
{
    const uint64_t freeBefore = freeBytes(volume);
    std::unique_ptr<FileWriter> writer;
    CHECK_STATUS(Status::DiskFull, volume.createFile("/too big", freeBefore + 1, writer));
    CHECK(!contains(volume, "/", "too big"));

    // The announced size may be wrong, so running out of space halfway has to work too.
    CHECK_OK(volume.createFile("/too big", 0, writer));
    const Bytes chunk = makePattern(BUFFER_BYTES, 1);
    Status status = Status::Ok;
    for (uint64_t written = 0; status == Status::Ok; written += chunk.size()) {
        CHECK(written <= freeBefore);
        status = writer->write(chunk.data(), uint32_t(chunk.size()));
    }

    CHECK(status == Status::DiskFull);
    writer.reset();
    CHECK(!contains(volume, "/", "too big"));
    CHECK(isFreedAgain(volume, freeBefore));
}

// Fills the volume with one file, up to the last cluster. Nothing behind that may be touched, however the file is read.
void testLastCluster(const std::string& image, uint32_t sectorSize)
{
    const std::unique_ptr<Volume> volume = mountImage(std::make_shared<ImageDevice>(image, sectorSize));
    const Bytes data = makePattern(size_t(freeBytes(*volume)) - 5, 1);
    CHECK_OK(writeFile(*volume, "/all", data));
    CHECK(freeBytes(*volume) == 0);

    for (const uint32_t step : {777u, 1000u, 4096u, 100000u, BUFFER_BYTES})
        CHECK(readFile(*volume, "/all", step) == data);
}

// Whatever request fails, the volume must report it and stay mountable.
void testFailingDevice(const std::string& image, uint32_t sectorSize)
{
    const auto device = std::make_shared<ImageDevice>(image, sectorSize);
    int failures = 0;
    for (int healthyRequests = 0; healthyRequests < 80; ++healthyRequests) {
        device->stopFailing();
        const std::unique_ptr<Volume> volume = mountImage(device);
        const uint64_t requestsBefore = device->requestCount();
        device->failAfter(healthyRequests, Status::DeviceRemoved);

        const Status results[] = {
            volume->createFolder("/fail"),
            writeFile(*volume, "/fail/file", makePattern(200000, 4)),
            volume->rename("/fail/file", "/fail/renamed"),
            volume->remove("/fail/renamed"),
            volume->remove("/fail"),
        };
        if (std::find(std::begin(results), std::end(results), Status::DeviceRemoved) != std::end(results)) {
            ++failures;
        } else {
            CHECK(device->requestCount() - requestsBefore <= uint64_t(healthyRequests)); // no request has failed
            break;
        }
    }

    CHECK(failures > 5);
}

} // namespace

int main(int argumentCount, char** arguments)
{
    CHECK(argumentCount >= 3);
    const uint32_t sectorSize = argumentCount > 3 ? uint32_t(std::atoi(arguments[3])) : 512;
    if (std::strcmp(arguments[1], "--failures") == 0) {
        testFailingDevice(arguments[2], sectorSize);
        return 0;
    }

    if (std::strcmp(arguments[1], "--last-cluster") == 0) {
        testLastCluster(arguments[2], sectorSize);
        return 0;
    }

    const std::string image = arguments[1];
    const auto device = std::make_shared<ImageDevice>(image, sectorSize);
    std::unique_ptr<Volume> volume = mountImage(device);
    CHECK(std::strcmp(volume->fileSystemName(), arguments[2]) == 0);

    testFilesOfManySizes(*volume);
    testNames(*volume);
    testRename(*volume);
    testRemoveAndAttributes(*volume);
    testUnfinishedFilesDisappear(*volume);
    testFolderWithManyEntries(*volume, *device);
    testFullDrive(*volume);

    // Everything must still be there after a remount, this time write-protected.
    CHECK_OK(volume->settle());
    volume.reset();
    device->setWritable(false);
    volume = mountImage(device);

    CHECK(readFile(*volume, "/sizes/1048583.bin") == makePattern(1048583, 1048583));
    CHECK(contains(*volume, "/moved folder", "moved.bin"));

    CHECK_STATUS(Status::ReadOnly, volume->createFolder("/x"));
    CHECK_STATUS(Status::ReadOnly, volume->remove("/hidden.sys"));
    CHECK_STATUS(Status::ReadOnly, volume->rename("/hidden.sys", "/x"));
    CHECK_STATUS(Status::ReadOnly, writeFile(*volume, "/x", {}));

    std::printf("ok: %s\n", image.c_str());
}
