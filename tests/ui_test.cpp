// SPDX-License-Identifier: GPL-3.0-or-later
//
// Runs the real user interface on the development machine, with disk images
// for drives and a script in place of the gamepad.
//
// usage: ui_test <folder for screenshots> <name=image>... < script
// A name that starts with '+' is for a drive that is plugged in later. If a USB disk has several partitions,
// the others get the next names.
//
// The script consists of the following words. Spaces inside of a word are written as _.
//   Up Down Left Right A B X Y White Black Start Back LT RT LS   press a button. LS: the left stick
//   hold:<buttons>:<milliseconds>   keep a button pressed for some time, or several, such as A+Down
//   shot:<name>      save the screen as <name>.ppm
//   plug:<name>      plug in a drive, which is getting ready from now on. For "C:", let the hard drive open a partition
//   ready:<name>     the drive has become ready
//   unplug:<name>    pull out a drive
//   notice, quiet    there must be a notice about a drive in the corner, or none
//   warning          there must be a warning about critical files
//   title:<text>     there must be a dialog with this title
//   text:<text>      there must be a dialog with this text, up to the end of the line and not under the cursor.
//   line:<text>      the text editor must have its cursor on a line with this text, up to the end of the line
//   mark:<text>      the same for a part of the line
//   footer:<text>    this must be written below the text or the files
//   hint:<text>      a button must have this meaning in the line at the bottom
//   typed:<text>     the keyboard must show this text, with the caret where '|' is
//   wait             let six seconds pass
//   protect:<name>   make a USB drive write-protected
//   pull:<name>:<n>  pull out a drive as soon as it has got n more requests
//   fail:<name>:<n>  the same with an error of the drive, which stays plugged in
//   pc:<change>      let change_on_pc.sh change an unplugged drive
//   drive:<name>_<description>,_<format>   there must be this drive
//   absent:<name>    there must be no such drive
//   launch:<path>    the last program start must have been this one
//   exists:<path>, gone:<path>   there must be such a file or folder, or none
//   size:<bytes>:<path>          there must be a file of this size
//   closed           the user interface must have ended
// Text after '#' is a comment.

#include "check.h"
#include "core/critical_items.h"
#include "forwarding_volume.h"
#include "image_device.h"
#include "ui/dialogs.h"
#include "ui/file_manager_window.h"
#include "volume_support.h"

#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <thread>

namespace {

const std::map<std::string, Button> BUTTONS = {
    {"Up", Button::Up},
    {"Down", Button::Down},
    {"Left", Button::Left},
    {"Right", Button::Right},
    {"A", Button::A},
    {"B", Button::B},
    {"X", Button::X},
    {"Y", Button::Y},
    {"White", Button::White},
    {"Black", Button::Black},
    {"Start", Button::Start},
    {"Back", Button::Back},
    {"LT", Button::LeftTrigger},
    {"RT", Button::RightTrigger},
    {"LS", Button::LeftStick},
};

std::deque<std::string> readScript(std::istream& input)
{
    std::deque<std::string> words;
    for (std::string line; std::getline(input, line);) {
        std::istringstream text(line.substr(0, line.find('#')));
        for (std::string word; text >> word;)
            words.push_back(word);
    }

    return words;
}

std::string withSpaces(std::string text)
{
    std::replace(text.begin(), text.end(), '_', ' ');
    return text;
}

// Knows critical files, as KernelVolume does.
class HardDriveVolume final : public ForwardingVolume {
public:
    explicit HardDriveVolume(std::unique_ptr<Volume> volume) : ForwardingVolume(*volume), owned_(std::move(volume)) {}

    const char* criticalReason(const std::string& path) override
    {
        return findCriticalReason(volume_, isSystemDrive(volume_), path);
    }

private:
    std::unique_ptr<Volume> owned_;
};

class ScriptedPlatform final : public Platform {
public:
    ScriptedPlatform(std::string shotFolder, std::deque<std::string> script)
        : shotFolder_(std::move(shotFolder)), script_(std::move(script)), worker_([this] { runWorker(); })
    {}

    ~ScriptedPlatform() override
    {
        runOnWorker(nullptr);
        worker_.join();
    }

    void addDrive(const std::string& name, const std::string& image)
    {
        if (name[0] == '+')
            images_[name.substr(1)] = image;
        else
            mount(name, image);
    }

    void mount(const std::string& name, const std::string& image)
    {
        if (isUsbDrive(name)) {
            disks_.push_back({std::make_shared<ImageDevice>(image), nullptr});
            addDrivesOf(uint32_t(disks_.size()), name);
        } else {
            addHardDrive(name, image);
        }
    }

    bool isScriptDone() const { return script_.empty(); }

    void expectClosed()
    {
        CHECK(!script_.empty() && script_.front() == "closed");
        script_.pop_front();
    }

    // ---- Platform ----

    void show(const Canvas& canvas, const Rect& area) override
    {
        shown_.restore(area, canvas.copyOf(area));

        const bool isNotice = area.y == DriveNotice::AREA.y; // its spinner may turn for a long time
        if (!isNotice)
            framesSinceShow_ = 0;
    }

    void waitForNextFrame() override
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        milliseconds_ += MILLISECONDS_PER_FRAME;
        ++framesSinceShow_;
    }

    uint32_t milliseconds() override { return milliseconds_++; } // time also passes between two calls

    ButtonSet heldButtons() override
    {
        ButtonSet held;

        if (milliseconds_ < endOfHolding_)
            return heldLong_;

        if (wasPressed_ || !isWaitingForInput()) { // every button is released for a frame
            wasPressed_ = false;
            return held;
        }

        while (!script_.empty() && script_.front() != "closed") {
            const std::string word = script_.front();
            script_.pop_front();

            if (const auto button = BUTTONS.find(word); button != BUTTONS.end()) {
                held.add(button->second);
                wasPressed_ = true;
                return held;
            }

            if (word.rfind("hold:", 0) == 0) {
                const size_t separator = word.rfind(':');
                std::istringstream buttons(word.substr(5, separator - 5));

                heldLong_ = {};
                for (std::string button; std::getline(buttons, button, '+');)
                    heldLong_.add(BUTTONS.at(button));

                endOfHolding_ = milliseconds_ + std::stoi(word.substr(separator + 1));
                wasPressed_ = true;
                return heldLong_;
            }

            if (!runCommand(word))
                return held;
        }

        CHECK(!script_.empty()); // every script ends with "closed"
        return held;
    }

    void runOnWorker(std::function<void()> job) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        jobs_.push_back(std::move(job));
        ++unfinishedJobs_;
        jobAdded_.notify_one();
    }

    std::vector<Drive> drives() override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<Drive> drives = drives_;
        for (const std::string& name : gettingReady_) {
            Drive& drive = drives.emplace_back();
            drive.name = isUsbDrive(name) ? "" : name;
            drive.description = isUsbDrive(name) ? "USB drive" : HARD_DRIVE;
            drive.status = Status::NotReady;
            drive.usbDevice = usbDeviceOf(name);
        }

        return drives;
    }

    uint32_t drivesRevision() override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return revision_;
    }

    void refreshDrives() override
    {
        std::lock_guard<std::mutex> lock(mutex_);

        for (Drive& drive : drives_) {
            if (drive.volume)
                CHECK_OK(drive.volume->querySpace(drive.space));
        }

        ++revision_;
    }

    Status formatDisk(const Drive& drive, const FormatSettings& settings, ProgressListener& listener) override
    {
        const uint32_t diskId = drive.disk.id;
        Disk& disk = disks_[diskId - 1];
        std::string firstName;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto isOnDisk = [diskId](const Drive& drive) { return drive.disk.id == diskId; };
            const auto first = std::find_if(drives_.begin(), drives_.end(), isOnDisk);
            if (first == drives_.end())
                return Status::DeviceRemoved;

            firstName = first->name;
            removeDrivesOf(diskId);
        }

        disk.access->detach();
        const Status status = ::formatDisk(disk.image, settings, listener);
        if (status != Status::DeviceRemoved)
            addDrivesOf(diskId, status == Status::Ok ? drive.name : firstName);

        return status;
    }

    void launch(const Drive& drive, const std::string& path) override { launched_ = drive.name + path; }
    void returnToDashboard() override {}

private:
    static constexpr int MILLISECONDS_PER_FRAME = 16;
    static constexpr char HARD_DRIVE[] = "Xbox HDD";

    static bool isUsbDrive(const std::string& name) { return name[0] == 'U'; }
    static uint32_t usbDeviceOf(const std::string& name) { return isUsbDrive(name) ? name[std::strlen("USB")] : 0; }

    struct Disk {
        std::shared_ptr<ImageDevice> image;
        std::shared_ptr<DetachableDevice> access; // through which its volumes reach it
    };

    void addHardDrive(const std::string& name, const std::string& image)
    {
        Drive drive;
        drive.name = name;
        drive.description = HARD_DRIVE;
        drive.kernelDevice = "\\Device\\Harddisk0\\Partition1";

        PartitionScheme scheme;
        std::unique_ptr<Volume> volume = mountImage(std::make_shared<ImageDevice>(image), scheme);

        drive.partitioning = nameOf(scheme);
        drive.format = volume->fileSystemName();
        CHECK_OK(volume->querySpace(drive.space));
        drive.hasSpace = true;
        drive.volume = std::make_shared<HardDriveVolume>(std::move(volume));

        std::lock_guard<std::mutex> lock(mutex_);
        drives_.push_back(std::move(drive));
        ++revision_;
    }

    void addDrivesOf(uint32_t diskId, std::string name)
    {
        Disk& disk = disks_[diskId - 1];
        disk.access = std::make_shared<DetachableDevice>(disk.image);
        const uint32_t usbDevice = usbDeviceOf(name);
        for (Drive& drive : openDrives(disk.access, "")) {
            drive.name = name;
            ++name[std::strlen("USB")];
            drive.usbDevice = usbDevice;
            drive.disk.id = diskId;

            if (drive.volume) {
                CHECK_OK(drive.volume->querySpace(drive.space));
                drive.hasSpace = true;
            }

            std::lock_guard<std::mutex> lock(mutex_);
            drives_.push_back(std::move(drive));
            ++revision_;
        }
    }

    // To be called with the mutex.
    void removeDrivesOf(uint32_t diskId)
    {
        const auto isOnDisk = [diskId](const Drive& drive) { return drive.disk.id == diskId; };
        drives_.erase(std::remove_if(drives_.begin(), drives_.end(), isOnDisk), drives_.end());
        ++revision_;
    }

    // The storage worker has nothing to do while the script runs, so the drives do not change.
    const Drive& driveNamed(const std::string& name) const
    {
        const auto hasName = [&name](const Drive& drive) { return drive.name == name; };
        const auto drive = std::find_if(drives_.begin(), drives_.end(), hasName);
        CHECK(drive != drives_.end());
        return *drive;
    }

    uint32_t diskIdOf(const std::string& driveName) const
    {
        const uint32_t diskId = driveNamed(driveName).disk.id;
        CHECK(diskId != 0);
        return diskId;
    }

    // `description` is what the list of drives shows, such as "USB1: M_FAT32, FAT32".
    bool hasDrive(const std::string& description) const
    {
        const auto matches = [&description](const Drive& drive) {
            return withSpaces(drive.title() + ", " + drive.format) == description;
        };

        return std::any_of(drives_.begin(), drives_.end(), matches);
    }

    // True when the user interface has settled: nothing is running, or a
    // running job has put up a question.
    bool isWaitingForInput()
    {
        constexpr int SETTLED_FRAMES = 10;
        constexpr int QUESTION_FRAMES = 100; // progress is drawn more often than this
        std::lock_guard<std::mutex> lock(mutex_);
        return framesSinceShow_ > (unfinishedJobs_ == 0 ? SETTLED_FRAMES : QUESTION_FRAMES);
    }

    // Returns false when the user interface has to react before the script goes on.
    bool runCommand(const std::string& word)
    {
        const std::string command = word.substr(0, word.find(':'));
        const std::string argument = word.substr(word.find(':') + 1);

        if (command == "shot") {
            std::ofstream file(shotFolder_ + "/" + argument + ".ppm", std::ios::binary);
            file << "P6 " << Canvas::WIDTH << " " << Canvas::HEIGHT << " 255\n";
            for (int i = 0; i < Canvas::WIDTH * Canvas::HEIGHT; ++i) {
                const uint32_t pixel = shown_.pixels()[i];
                file.put(char(pixel >> 16)).put(char(pixel >> 8)).put(char(pixel));
            }

            CHECK(file.good());
            return true;
        }

        if (command == "launch") {
            CHECK(launched_ == argument);
            return true;
        }

        if (command == "exists" || command == "gone") {
            Entry entry;
            CHECK_STATUS(command == "exists" ? Status::Ok : Status::NotFound, stat(withSpaces(argument), entry));
            return true;
        }

        if (command == "size") {
            Entry entry;
            CHECK_OK(stat(argument.substr(argument.find(':') + 1), entry));
            CHECK(entry.size == std::stoull(argument));
            return true;
        }

        if (command == "notice" || command == "quiet") {
            const int lastPixelOfFrame = Canvas::WIDTH * (DriveNotice::AREA.bottom() - 1) + DriveNotice::AREA.right()
                                       - 1;
            CHECK((shown_.pixels()[lastPixelOfFrame] == theme::ACCENT) == (command == "notice"));
            return true;
        }

        if (command == "title") {
            CHECK(showsTitle(withSpaces(argument)));
            return true;
        }

        if (command == "text") {
            CHECK(showsText(BODY_FONT, theme::DIALOG, theme::TEXT, withSpaces(argument)));
            return true;
        }

        if (command == "line") {
            CHECK(showsText(BODY_FONT, theme::CURSOR, theme::CURSOR_TEXT, withSpaces(argument)));
            return true;
        }

        if (command == "footer") {
            CHECK(showsText(BODY_FONT, theme::PANEL, theme::FAINT_TEXT, withSpaces(argument))
                  || showsText(BODY_FONT, theme::PANEL, theme::ACCENT, withSpaces(argument)));
            return true;
        }

        if (command == "mark") {
            CHECK(showsText(BODY_FONT, theme::CURSOR, theme::CURSOR_TEXT, withSpaces(argument), 0));
            return true;
        }

        if (command == "hint") {
            CHECK(showsText(BODY_FONT, theme::BACKGROUND, theme::FAINT_TEXT, withSpaces(argument)));
            return true;
        }

        if (command == "pull" || command == "fail") {
            const size_t separator = argument.rfind(':');
            const Status error = command == "pull" ? Status::DeviceRemoved : Status::IoError;
            disks_[diskIdOf(argument.substr(0, separator)) - 1].image->failAfter(
                std::stoi(argument.substr(separator + 1)), error);
            return true;
        }

        if (command == "typed") {
            CHECK(showsTyped(withSpaces(argument)));
            return true;
        }

        if (command == "warning") {
            CHECK(showsTitle(CRITICAL_TITLE));
            return true;
        }

        if (command == "drive") {
            CHECK(hasDrive(withSpaces(argument)));
            return true;
        }

        if (command == "absent") {
            CHECK(std::none_of(drives_.begin(), drives_.end(),
                               [&argument](const Drive& drive) { return drive.name == argument; }));
            return true;
        }

        if (command == "protect") {
            disks_[diskIdOf(argument) - 1].image->setWritable(false);
            return true;
        }

        if (command == "pc") {
            CHECK(std::system(("change_on_pc.sh " + argument).c_str()) == 0);
            return true;
        }

        if (command == "wait") {
            framesSinceShow_ = -6000 / MILLISECONDS_PER_FRAME;
            return false;
        }

        framesSinceShow_ = 0;

        if (command == "plug") {
            CHECK(images_.count(argument) == 1);
            std::lock_guard<std::mutex> lock(mutex_);
            gettingReady_.insert(argument);
            ++revision_;
            return false;
        }

        if (command == "ready") {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                CHECK(gettingReady_.erase(argument) == 1);
            }

            mount(argument, images_[argument]);
            return false;
        }

        CHECK(command == "unplug");
        std::lock_guard<std::mutex> lock(mutex_);
        const uint32_t diskId = diskIdOf(argument);
        disks_[diskId - 1].image->failAfter(0, Status::DeviceRemoved);
        removeDrivesOf(diskId);
        return false;
    }

    bool showsTitle(const std::string& title) const
    {
        return showsText(TITLE_FONT, theme::ACTIVE_HEADER, theme::ACTIVE_HEADER_TEXT, title);
    }

    // Looks for a text with nothing behind it, wherever it is on the screen.
    bool showsText(const Font& font, Color background, Color color, const std::string& text,
                   int emptyWidth = theme::PADDING) const // more than a space
    {
        const Rect area = {0, 0, font.widthOf(text) + emptyWidth, font.lineHeight};
        Canvas expected;
        expected.fill(area, background);
        expected.drawText(font, area, color, text);
        return shows(expected, area);
    }

    bool showsTyped(std::string text) const
    {
        const int caret = BODY_FONT.widthOf(text.substr(0, text.find('|')));
        text.erase(text.find('|'), 1);
        const Rect area = {0, 0, std::max(BODY_FONT.widthOf(text), caret + 2), BODY_FONT.lineHeight};

        Canvas expected;
        expected.fill(area, theme::TRACK);
        expected.drawText(BODY_FONT, area, theme::TEXT, text);
        expected.fill({caret, 0, 2, area.height}, theme::ACCENT);
        return shows(expected, area);
    }

    // Looks for the part `area` of a picture, wherever it is on the screen.
    bool shows(const Canvas& expected, const Rect& area) const
    {
        const auto isAt = [&](int x, int y) {
            for (int row = 0; row < area.height; ++row) {
                const uint32_t* pixels = expected.pixels() + row * Canvas::WIDTH;
                if (!std::equal(pixels, pixels + area.width, shown_.pixels() + (y + row) * Canvas::WIDTH + x))
                    return false;
            }

            return true;
        };

        for (int y = 0; y + area.height <= Canvas::HEIGHT; ++y) {
            for (int x = 0; x + area.width <= Canvas::WIDTH; ++x) {
                if (isAt(x, y))
                    return true;
            }
        }

        return false;
    }

    // `path` begins with the name of a drive.
    Status stat(const std::string& path, Entry& entry) const
    {
        const size_t nameLength = path.find('/');
        return driveNamed(path.substr(0, nameLength)).volume->stat(path.substr(nameLength), entry);
    }

    void runWorker()
    {
        for (;;) {
            std::unique_lock<std::mutex> lock(mutex_);
            jobAdded_.wait(lock, [this] { return !jobs_.empty(); });
            const std::function<void()> job = std::move(jobs_.front());
            jobs_.pop_front();
            lock.unlock();

            if (!job)
                return;

            job();
            lock.lock();
            --unfinishedJobs_;

            if (framesSinceShow_ > 0)
                framesSinceShow_ = 0; // the user interface has not reacted to the end of the job yet
        }
    }

    std::string shotFolder_;
    std::deque<std::string> script_;
    std::map<std::string, std::string> images_; // of the drives that are plugged in later
    std::vector<Disk> disks_; // DiskInfo::id is the position in here, counted from 1
    std::string launched_;
    Canvas shown_;
    std::atomic<int> framesSinceShow_ = 0; // of anything but the notice in the corner
    uint32_t milliseconds_ = 0;
    bool wasPressed_ = false;
    ButtonSet heldLong_; // until endOfHolding_
    uint32_t endOfHolding_ = 0;

    std::mutex mutex_; // guards what follows
    std::condition_variable jobAdded_;
    std::deque<std::function<void()>> jobs_;
    int unfinishedJobs_ = 0;
    std::vector<Drive> drives_;
    std::set<std::string> gettingReady_; // the names that drives will have when they are ready
    uint32_t revision_ = 0;
    std::thread worker_; // last, as it uses everything above
};

} // namespace

int main(int argumentCount, char** arguments)
{
    CHECK(argumentCount >= 3);
    ScriptedPlatform platform(arguments[1], readScript(std::cin));
    for (int i = 2; i < argumentCount; ++i) {
        const std::string argument = arguments[i];
        const size_t separator = argument.find('=');
        CHECK(separator != std::string::npos);
        platform.addDrive(argument.substr(0, separator), argument.substr(separator + 1));
    }

    FileManagerWindow(platform).run();
    platform.expectClosed();
    CHECK(platform.isScriptDone());
}
