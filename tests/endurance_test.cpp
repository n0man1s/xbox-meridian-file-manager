// SPDX-License-Identifier: GPL-3.0-or-later
//
// Works on two drives for a long time, as a user could do it, and compares their contents with what they should be.
// Finally looks for anything that grows with the time: memory that is not given back, and space on the drives.
//
// usage: endurance_test <image> <image> <rounds> <seed>
// Leaves files on both drives, so that other programs can look for lost and shared clusters.

#include "check.h"
#include "image_device.h"
#include "operation_support.h"

#include <algorithm>
#include <array>
#include <random>

// Part of the address sanitizer. Not all compilers come with its header.
extern "C" size_t __sanitizer_get_current_allocated_bytes();

namespace {

constexpr int CHANGES_PER_ROUND = 60;
constexpr uint64_t LARGEST_FILE_BYTES = 300000;
constexpr uint64_t MOST_BYTES = 6000000; // on a drive, so that it never becomes full

// A drive, and what should be on it.
struct TestedDrive {
    std::shared_ptr<ImageDevice> device;
    std::unique_ptr<Volume> volume;
    Tree tree;

    void mount() { volume = mountImage(device); }

    void unplug()
    {
        CHECK_OK(volume->settle());
        volume.reset();
    }
};

class Endurance {
public:
    Endurance(const std::string& firstImage, const std::string& secondImage, uint32_t seed) : random_(seed)
    {
        drives_[0].device = std::make_shared<ImageDevice>(firstImage);
        drives_[1].device = std::make_shared<ImageDevice>(secondImage);
    }

    void runRound()
    {
        for (TestedDrive& drive : drives_)
            drive.mount();

        for (int i = 0; i < CHANGES_PER_ROUND; ++i)
            changeSomething();

        for (TestedDrive& drive : drives_) {
            CHECK(readTree(*drive.volume) == drive.tree);
            drive.unplug();
            drive.mount();
            CHECK(readTree(*drive.volume) == drive.tree);
            drive.unplug();
        }
    }

    // The free space of both drives when nothing is on them.
    std::array<uint64_t, 2> freeBytesWhenEmpty()
    {
        std::array<uint64_t, 2> freeBytes;
        for (size_t i = 0; i < drives_.size(); ++i) {
            TestedDrive& drive = drives_[i];
            drive.mount();
            removeEverything(*drive.volume);
            drive.tree.clear();

            CHECK_OK(drive.volume->settle());
            freeBytes[i] = querySpace(*drive.volume).freeBytes;
            drive.unplug();
        }

        return freeBytes;
    }

private:
    int number(int limit) { return int(random_() % uint32_t(limit)); }

    // One of few names, so that many of them exist already. Files and folders never share a name.
    std::string someName(bool isFolder)
    {
        const std::string name = number(3) == 0 ? "a longer name for number " : "name";
        return name + std::to_string(number(12)) + (isFolder ? "" : ".bin");
    }

    std::string someContents()
    {
        const uint64_t limit = number(3) == 0 ? LARGEST_FILE_BYTES : 5000;
        std::string contents(random_() % limit, '\0');
        std::generate(contents.begin(), contents.end(), [this] { return char(random_()); });
        return contents;
    }

    std::string someFolder(const Tree& tree)
    {
        std::vector<std::string> folders = {path::ROOT};
        for (const auto& [path, contents] : tree)
            if (path.back() == '/')
                folders.push_back(path.substr(0, path.size() - 1));

        return folders[number(int(folders.size()))];
    }

    // As in the tree: folders end with a slash.
    std::string someItem(const Tree& tree)
    {
        return tree.empty() ? "" : std::next(tree.begin(), number(int(tree.size())))->first;
    }

    static std::string withoutSlash(const std::string& item)
    {
        return item.back() == '/' ? item.substr(0, item.size() - 1) : item;
    }

    static uint64_t sizeOf(const Tree& tree)
    {
        uint64_t bytes = 0;
        for (const auto& [path, contents] : tree)
            bytes += contents.size();

        return bytes;
    }

    // Takes the item, and everything in it, out of the tree.
    static Tree cut(Tree& tree, const std::string& item)
    {
        Tree result;
        for (auto i = tree.lower_bound(item); i != tree.end() && i->first.compare(0, item.size(), item) == 0;) {
            const bool isPartOfItem = item.back() == '/' || i->first == item;
            if (isPartOfItem)
                result.insert(*i);

            i = isPartOfItem ? tree.erase(i) : std::next(i);
        }

        return result;
    }

    void changeSomething()
    {
        TestedDrive& drive = drives_[number(2)];

        switch (number(6)) {
        case 0: return createFile(drive);
        case 1: return createFolder(drive);
        case 2: return rename(drive);
        case 3: return remove(drive);
        case 4: return transfer(drive, drives_[number(2)], false);
        case 5: return transfer(drive, drives_[number(2)], true);
        }
    }

    void createFile(TestedDrive& drive)
    {
        const std::string path = path::join(someFolder(drive.tree), someName(false));
        const std::string contents = someContents();
        if (sizeOf(drive.tree) + contents.size() > MOST_BYTES)
            return;

        const Status expected = drive.tree.count(path) ? Status::AlreadyExists : Status::Ok;
        std::unique_ptr<FileWriter> writer;
        CHECK_STATUS(expected, drive.volume->createFile(path, contents.size(), writer));
        if (expected != Status::Ok)
            return;

        const bool isCanceled = number(8) == 0;
        const size_t end = isCanceled ? contents.size() / 2 : contents.size();
        for (size_t position = 0; position < end;) {
            const size_t bytes = std::min<size_t>(end - position, 1 + number(100000));
            CHECK_OK(writer->write(&contents[position], uint32_t(bytes)));
            position += bytes;
        }

        if (isCanceled)
            return;

        CHECK_OK(writer->commit({2004, 6, 15, 12, 0, 0}, {}));
        drive.tree[path] = contents;
    }

    void createFolder(TestedDrive& drive)
    {
        const std::string path = path::join(someFolder(drive.tree), someName(true));
        if (path.size() > 200)
            return;

        const Status expected = drive.tree.count(path + "/") ? Status::AlreadyExists : Status::Ok;
        CHECK_STATUS(expected, drive.volume->createFolder(path));
        drive.tree[path + "/"] = "";
    }

    void rename(TestedDrive& drive)
    {
        const std::string item = someItem(drive.tree);
        if (item.empty())
            return;

        const std::string ending = item.back() == '/' ? "/" : "";
        const std::string newItem = path::join(path::parentOf(withoutSlash(item)), someName(!ending.empty())) + ending;

        const Status expected = drive.tree.count(newItem) && newItem != item ? Status::AlreadyExists : Status::Ok;
        CHECK_STATUS(expected, drive.volume->rename(withoutSlash(item), withoutSlash(newItem)));
        if (expected == Status::Ok)
            place(cut(drive.tree, item), item, newItem, drive.tree);
    }

    void remove(TestedDrive& drive)
    {
        const std::string item = someItem(drive.tree);
        if (item.empty())
            return;

        ScriptedListener listener;
        CHECK_OK(FileOperation(listener).remove(selectionOf(drive, item)));
        CHECK(listener.errors == 0);
        cut(drive.tree, item);
    }

    // Copies or moves an item into some folder. What has the same names there is replaced.
    void transfer(TestedDrive& source, TestedDrive& target, bool isMove)
    {
        const std::string item = someItem(source.tree);
        const std::string folder = someFolder(target.tree);
        const bool isSameDrive = &source == &target;

        if (item.empty() || sizeOf(source.tree) + sizeOf(target.tree) > MOST_BYTES)
            return;

        const bool staysInFolder = isSameDrive && folder == path::parentOf(withoutSlash(item));
        const bool isIntoItself = isSameDrive && path::isSameOrInside(folder, withoutSlash(item));
        if (staysInFolder || isIntoItself || folder.size() > 200)
            return;

        const std::string newItem = path::join(folder, path::nameOf(withoutSlash(item)))
                                  + (item.back() == '/' ? "/" : "");
        if (isSameDrive && newItem.back() == '/' && path::isSameOrInside(withoutSlash(item), withoutSlash(newItem)))
            return; // would be merged with a folder around it

        ScriptedListener listener;
        listener.conflictAnswer = ConflictAnswer::Replace;
        FileOperation operation(listener);
        const Selection selection = selectionOf(source, item);
        CHECK_OK(isMove ? operation.move(selection, *target.volume, folder)
                        : operation.copy(selection, *target.volume, folder));
        CHECK(listener.errors == 0);

        Tree moved = cut(source.tree, item);
        if (!isMove)
            source.tree.insert(moved.begin(), moved.end());

        place(moved, item, newItem, target.tree);
    }

    static void place(const Tree& moved, const std::string& item, const std::string& newItem, Tree& tree)
    {
        for (const auto& [path, contents] : moved)
            tree[newItem + path.substr(item.size())] = contents;
    }

    static Selection selectionOf(TestedDrive& drive, const std::string& item)
    {
        return select(*drive.volume, path::parentOf(withoutSlash(item)), {path::nameOf(withoutSlash(item))});
    }

    std::array<TestedDrive, 2> drives_;
    std::mt19937 random_;
};

} // namespace

int main(int argumentCount, char** arguments)
{
    CHECK(argumentCount == 5);
    const int rounds = std::atoi(arguments[3]);
    Endurance endurance(arguments[1], arguments[2], uint32_t(std::atoi(arguments[4])));

    // The first rounds may take something for good, such as space for longer folders.
    constexpr int WARM_UP_ROUNDS = 3;
    for (int i = 0; i < WARM_UP_ROUNDS; ++i)
        endurance.runRound();

    const std::array<uint64_t, 2> freeBytes = endurance.freeBytesWhenEmpty();
    const size_t memoryBytes = __sanitizer_get_current_allocated_bytes();

    for (int i = 0; i < rounds; ++i)
        endurance.runRound();

    const std::array<uint64_t, 2> freeBytesAfterwards = endurance.freeBytesWhenEmpty();
    const size_t memoryBytesAfterwards = __sanitizer_get_current_allocated_bytes();

    std::printf("memory: %zu, then %zu bytes\n", memoryBytes, memoryBytesAfterwards);
    for (int i = 0; i < 2; ++i)
        std::printf("free on drive %d: %llu, then %llu bytes\n", i, (unsigned long long)freeBytes[i],
                    (unsigned long long)freeBytesAfterwards[i]);

    CHECK(memoryBytesAfterwards <= memoryBytes);

    // The root folder and the file table of NTFS keep the space that they needed once. More must not be lost.
    constexpr uint64_t MOST_KEPT_BYTES = 512 * 1024;
    for (size_t i = 0; i < freeBytes.size(); ++i)
        CHECK(freeBytesAfterwards[i] + MOST_KEPT_BYTES >= freeBytes[i]);

    endurance.runRound();
}
