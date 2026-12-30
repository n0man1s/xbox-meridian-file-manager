// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/critical_items.h"

#include "core/path.h"
#include "core/text.h"

namespace {

constexpr uint64_t SYSTEM_DRIVE_BYTES = 500 * 1024 * 1024; // of C: on every Xbox, wherever a soft-mod shows it

// These have to be true for an item, for what is inside of it and for a folder around it.
constexpr char SYSTEM_DRIVE[] = "May be needed to start the Xbox";
constexpr char SAVED_GAMES[] = "Saved games, maybe soft-mod files";
constexpr char GAME_CONTENT[] = "Game downloads, updates, soundtracks, maybe soft-mod files";
constexpr char DASHBOARD[] = "May be needed to start the dashboard";
constexpr char SOFT_MOD[] = "Soft-mod or rescue menu files";
constexpr char MODCHIP[] = "May be needed by the modchip to start the Xbox";
constexpr char BACKUPS[] = "Backups that may be needed to repair the Xbox";

// These say what a mistake can do, because that differs.
constexpr char BIOS_SETTINGS[] = "BIOS settings. Mistakes can make the Xbox unstable or keep it from starting.";
constexpr char BIOS_LOADER[] = "BIOS loader settings. Mistakes can keep the Xbox from starting.";
constexpr char DASHBOARD_SHORTCUT[] = "Dashboard shortcut. Mistakes can keep the Xbox from starting.";
constexpr char DASHBOARD_SETTINGS[] =
    "Dashboard settings. Mistakes can reset them or keep the dashboard from starting.";

enum class Scope : uint8_t { WithContents, OnlyItself };

struct CriticalItem {
    const char* path; // in upper case, as text::foldCase() makes it
    Scope scope;
    const char* reason;
};

// On all partitions but the system drive, on which everything is critical.
constexpr CriticalItem CRITICAL_ITEMS[] = {
    {"/UDATA", Scope::OnlyItself, SAVED_GAMES}, // single games are for the user to manage
    {"/TDATA", Scope::OnlyItself, GAME_CONTENT},
    {"/UDATA/21585554", Scope::WithContents, SOFT_MOD},
    {"/UDATA/RESCUEDASH", Scope::WithContents, SOFT_MOD},
    {"/TDATA/RESCUEDASH", Scope::WithContents, SOFT_MOD},
    {"/NKP11", Scope::WithContents, SOFT_MOD},

    {"/XBMC4GAMERS", Scope::WithContents, DASHBOARD},
    {"/APPS/XBMC4GAMERS", Scope::WithContents, DASHBOARD},
    {"/APPLICATIONS/XBMC4GAMERS", Scope::WithContents, DASHBOARD},
    {"/XBMC-EMUSTATION", Scope::OnlyItself, DASHBOARD}, // also holds games
    {"/XBMC-EMUSTATION/DEFAULT.XBE", Scope::OnlyItself, DASHBOARD},
    {"/XBMC-EMUSTATION/SYSTEM", Scope::WithContents, DASHBOARD},
    {"/XBMC4XBOX", Scope::WithContents, DASHBOARD},
    {"/XBMC", Scope::WithContents, DASHBOARD},
    {"/DASHBOARD", Scope::WithContents, DASHBOARD},
    {"/DASH", Scope::WithContents, DASHBOARD},
    {"/ALT DASHBOARD", Scope::WithContents, DASHBOARD},
    {"/PREP", Scope::WithContents, SOFT_MOD}, // while Rocky5's soft-mod is being installed or changed
    {"/DEFAULT.XBE", Scope::OnlyItself, DASHBOARD},
    {"/DASHBOARD.XBE", Scope::OnlyItself, DASHBOARD},
    {"/EVOXDASH.XBE", Scope::OnlyItself, DASHBOARD},
    {"/XBMC.XBE", Scope::OnlyItself, DASHBOARD},
    {"/DEFAULT.CFG", Scope::OnlyItself, DASHBOARD}, // tells the program of the same name what to start
    {"/DASHBOARD.CFG", Scope::OnlyItself, DASHBOARD},
    {"/EVOXDASH.CFG", Scope::OnlyItself, DASHBOARD},
    {"/XBMC.CFG", Scope::OnlyItself, DASHBOARD},
    {"/EVOX.INI", Scope::OnlyItself, DASHBOARD},
    {"/CONFIG.XML", Scope::OnlyItself, DASHBOARD},
    {"/DASHLOADER.INI", Scope::OnlyItself, DASHBOARD},

    {"/CERBIOS", Scope::WithContents, MODCHIP},
    {"/X2CONFIG.INI", Scope::OnlyItself, MODCHIP},

    {"/BACKUPS", Scope::WithContents, BACKUPS},
    {"/BACKUP", Scope::WithContents, BACKUPS},
    {"/PROMETHEOS/BACKUP", Scope::WithContents, BACKUPS},
};

struct StartFile {
    const char* name; // in upper case
    const char* reason;
};

constexpr StartFile START_FILES[] = {
    {"CERBIOS.INI", BIOS_SETTINGS},
    {"IND-BIOS.CFG", BIOS_SETTINGS},
    {"X2CONFIG.INI", BIOS_SETTINGS},
    {"BOOT.CFG", BIOS_LOADER}, // this one and the next two belong to the Phoenix BIOS Loader
    {"BIOS.CFG", BIOS_LOADER},
    {"RECO.CFG", BIOS_LOADER},
    {"EVOXDASH.CFG", DASHBOARD_SHORTCUT},
    {"EVOX.INI", DASHBOARD_SETTINGS},
    {"DASHLOADER.INI", DASHBOARD_SETTINGS},
    {"CONFIG.XML", DASHBOARD_SETTINGS}, // of UnleashX
    {"GUISETTINGS.XML", DASHBOARD_SETTINGS}, // this one and the next two belong to XBMC
    {"PROFILES.XML", DASHBOARD_SETTINGS},
    {"GAMEPAD.XML", DASHBOARD_SETTINGS},
};

// If this cannot be determined, an unnecessary warning is better than none.
bool mayExist(Volume& partition, const std::string& path)
{
    Entry entry;
    return partition.stat(path, entry) != Status::NotFound;
}

} // namespace

bool isSystemDrive(Volume& partition)
{
    SpaceInfo space;
    const bool isTooLarge = partition.querySpace(space) == Status::Ok && space.totalBytes > SYSTEM_DRIVE_BYTES;
    return !isTooLarge && mayExist(partition, "/xboxdash.xbe"); // what the kernel starts when there is no disc
}

const char* findCriticalReason(Volume& partition, bool isOnSystemDrive, const std::string& path)
{
    if (isOnSystemDrive)
        return SYSTEM_DRIVE;

    const std::string foldedPath = text::foldCase(path);
    for (const CriticalItem& item : CRITICAL_ITEMS) {
        const bool isPartOfItem = item.scope == Scope::WithContents ? path::isSameOrInsideFolded(foldedPath, item.path)
                                                                    : foldedPath == item.path;
        const bool isAroundItem = path::isSameOrInsideFolded(item.path, foldedPath);
        if (isPartOfItem || (isAroundItem && mayExist(partition, item.path)))
            return item.reason;
    }

    return nullptr;
}

const char* findStartFileReason(const std::string& fileName)
{
    const std::string foldedName = text::foldCase(fileName);
    for (const StartFile& file : START_FILES) {
        if (foldedName == file.name)
            return file.reason;
    }

    return nullptr;
}
