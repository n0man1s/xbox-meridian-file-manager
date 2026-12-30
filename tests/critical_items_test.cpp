// SPDX-License-Identifier: GPL-3.0-or-later
//
// Checks which files and folders of a hard drive the user is warned about.
//
// usage: critical_items_test <image with FATX>

#include "check.h"
#include "core/critical_items.h"
#include "forwarding_volume.h"
#include "image_device.h"
#include "operation_support.h"
#include "volume_support.h"

#include <cstring>

namespace {

// A partition of another size, or one that cannot be read.
class PretendedPartition final : public ForwardingVolume {
public:
    PretendedPartition(Volume& volume, uint64_t totalBytes, Status error = Status::Ok)
        : ForwardingVolume(volume), totalBytes_(totalBytes), error_(error)
    {}

    Status querySpace(SpaceInfo& space) override
    {
        space.totalBytes = totalBytes_;
        return error_;
    }

    Status stat(const std::string& path, Entry& entry) override
    {
        return error_ != Status::Ok ? error_ : volume_.stat(path, entry);
    }

private:
    uint64_t totalBytes_;
    Status error_;
};

constexpr uint64_t MEGABYTE = 1024 * 1024;

bool isCritical(Volume& partition, const std::string& path)
{
    return findCriticalReason(partition, isSystemDrive(partition), path) != nullptr;
}

void testDataDrive(Volume& partition)
{
    // Whether they exist or not.
    for (const char* path : {"/UDATA",
                             "/udata",
                             "/TDATA",
                             "/XBMC4Gamers",
                             "/XBMC4GAMERS/system/keymap.xml",
                             "/default.xbe",
                             "/UDATA/21585554/save.bin",
                             "/Cerbios/cerbios.ini",
                             "/Apps/XBMC4Gamers/default.xbe",
                             "/XBMC-Emustation",
                             "/XBMC-Emustation/default.xbe",
                             "/XBMC-Emustation/system/keymaps/gamepad.xml",
                             "/Alt Dashboard/config.xml",
                             "/Prep/boot.cfg",
                             "/default.cfg",
                             "/dashboard.cfg",
                             "/evoxdash.cfg",
                             "/xbmc.cfg",
                             "/evox.ini",
                             "/config.xml",
                             "/dashloader.ini",
                             "/x2config.ini"})
        CHECK(isCritical(partition, path));

    for (const char* path : {"/UDATA/4d530004", "/UDATA/4d530004/save.bin", "/UDATA2", "/XBMC4Gamers (2)", "/Games",
                             "/Games/default.xbe", "/Apps/default.xbe", "/default.xbe.txt", "/XBMC-Emustation/roms",
                             "/XBMC-Emustation/systems", "/Games/default.cfg", "/Games/config.xml", "/readme.txt"})
        CHECK(!isCritical(partition, path));

    // An ordinary folder is critical as long as there is something critical in it.
    CHECK(!isCritical(partition, "/Apps"));
    CHECK_OK(partition.createFolder("/Apps"));
    CHECK(!isCritical(partition, "/Apps"));
    CHECK_OK(partition.createFolder("/Apps/XBMC4Gamers"));
    CHECK(isCritical(partition, "/Apps") && isCritical(partition, "/apps"));

    // A folder gets its own reason, not that of something inside it.
    CHECK_OK(partition.createFolder("/UDATA"));
    CHECK_OK(partition.createFolder("/UDATA/21585554"));
    CHECK(std::strstr(findCriticalReason(partition, false, "/UDATA"), "Saved games"));
    CHECK(std::strstr(findCriticalReason(partition, false, "/UDATA/21585554"), "rescue menu"));

    removeEverything(partition);
}

void testSystemDrive(Volume& partition)
{
    CHECK(!isSystemDrive(partition) && !isCritical(partition, "/fonts"));
    writeText(partition, "/XBOXDASH.XBE", "dashboard");
    CHECK(isSystemDrive(partition));

    for (const char* path : {"/xboxdash.xbe", "/fonts", "/nkpatcher/default.xbe", "/anything"})
        CHECK(isCritical(partition, path));

    // A soft-mod shows the real C: as another partition of the same size. A copy of the dashboard on E: means nothing.
    PretendedPartition ofSameSize(partition, 500 * MEGABYTE), larger(partition, 501 * MEGABYTE);
    CHECK(isSystemDrive(ofSameSize) && !isSystemDrive(larger));
    CHECK(!isCritical(larger, "/fonts") && isCritical(larger, "/UDATA"));

    removeEverything(partition);
}

// A warning too many is better than none.
void testUnreadableDrive(Volume& partition)
{
    PretendedPartition unreadable(partition, 0, Status::IoError);
    CHECK(isSystemDrive(unreadable));
    CHECK(findCriticalReason(unreadable, false, "/Apps") && !findCriticalReason(unreadable, false, "/Games"));
}

// By the name alone, on any drive.
void testStartFiles()
{
    for (const char* name : {"cerbios.ini", "Cerbios.INI", "ind-bios.cfg", "x2config.ini", "boot.cfg", "bios.cfg",
                             "reco.cfg", "evoxdash.cfg"})
        CHECK(std::strstr(findStartFileReason(name), "keep the Xbox from starting")
              || std::strstr(findStartFileReason(name), "unstable"));

    for (const char* name :
         {"evox.ini", "Dashloader.ini", "Config.xml", "guisettings.xml", "profiles.xml", "gamepad.xml"})
        CHECK(std::strstr(findStartFileReason(name), "keep the dashboard from starting"));

    for (const char* name : {"", "readme.txt", "cerbios.ini.txt", "my cerbios.ini", "default.cfg", "cerbios"})
        CHECK(!findStartFileReason(name));
}

} // namespace

int main(int argumentCount, char** arguments)
{
    CHECK(argumentCount == 2);
    const std::unique_ptr<Volume> partition = mountImage(std::make_shared<ImageDevice>(arguments[1]));

    testDataDrive(*partition);
    testSystemDrive(*partition);
    testUnreadableDrive(*partition);
    testStartFiles();
}
