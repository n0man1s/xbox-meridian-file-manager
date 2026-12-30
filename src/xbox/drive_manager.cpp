// SPDX-License-Identifier: GPL-3.0-or-later
#include "xbox/drive_manager.h"

#include "core/partition_table.h"
#include "xbox/kernel_volume.h"

#include <windows.h>
#include <xboxkrnl/xboxkrnl.h>

#include <algorithm>

namespace {

constexpr char DISC_DEVICE[] = "\\Device\\CdRom0";
constexpr ULONG TRAY_WITH_DISC = 0x60;
constexpr int DISC_ATTEMPTS = 5; // a disc takes a moment to spin up, and some are no Xbox discs at all
constexpr DWORD DISC_INTERVAL_MS = 500;

constexpr DWORD READY_TIMEOUT_MS = 30000; // hard drives take their time to spin up

} // namespace

bool DriveManager::refresh()
{
    if (refreshDisc())
        publish();

    refreshUsbUnits();
    const bool hasMoreToDo = measureNewDrives();

    const auto isUnused = [](const std::shared_ptr<Volume>& volume) { return volume.use_count() == 1; };
    retiredVolumes_.erase(std::remove_if(retiredVolumes_.begin(), retiredVolumes_.end(), isUnused),
                          retiredVolumes_.end());
    return hasMoreToDo;
}

void DriveManager::refreshAll()
{
    refresh();
    hardDrive_.refreshSpace();

    for (UsbUnit& unit : usbUnits_) {
        for (Drive& drive : unit.drives) {
            if (drive.volume && drive.volume->isWritable())
                drive.refreshSpace();

            unit.needsMeasuring |= !drive.space.isComplete;
        }
    }

    publish();
}

Status DriveManager::formatDisk(const Drive& drive, const FormatSettings& settings, ProgressListener& listener)
{
    const auto unit = std::find_if(usbUnits_.begin(), usbUnits_.end(),
                                   [&drive](const UsbUnit& unit) { return unit.disk && unit.diskId == drive.disk.id; });
    if (unit == usbUnits_.end())
        return Status::DeviceRemoved;

    // The drives that the user has seen were opened with this object. Once it notices that its medium was
    // replaced, it refuses everything.
    if (const Status identity = unit->disk->checkIdentity(); identity != Status::Ok)
        return identity;

    // A panel may still show one of the old volumes. Nothing that these still hold may reach the new file system.
    std::vector<std::string> names;
    for (const Drive& former : unit->drives)
        names.push_back(former.name);

    unit->access->detach();
    retire(unit->drives);
    publish();

    const Status status = ::formatDisk(unit->disk, settings, listener);
    addPartitions(*unit, names); // after an error, too, so that it can be tried again
    if (unit->drives.size() == 1)
        unit->drives[0].name = drive.name;

    publish();
    return status;
}

std::vector<Drive> DriveManager::drives() const
{
    std::vector<Drive> drives = hardDrive_.partitions();
    const std::vector<uint32_t> devices = UsbTransport::attachedIds();

    std::lock_guard<std::mutex> lock(mutex_);
    drives.insert(drives.end(), otherDrives_.begin(), otherDrives_.end());

    for (uint32_t device : devices) {
        if (settledDevices_.count(device) > 0)
            continue;

        Drive& placeholder = drives.emplace_back();
        placeholder.description = "USB drive";
        placeholder.status = Status::NotReady;
        placeholder.usbDevice = device;
    }

    return drives;
}

uint32_t DriveManager::revision() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_ + hardDrive_.revision() + UsbTransport::attachmentRevision();
}

bool DriveManager::refreshDisc()
{
    ULONG trayState = 0;
    ULONG trayChanges = 0; // so that a disc that was swapped during a long job is noticed as well
    if (!NT_SUCCESS(HalReadSMCTrayState(&trayState, &trayChanges)))
        return false;

    bool hasChanged = false;
    if (trayState != lastTrayState_ || trayChanges != lastTrayChanges_) {
        hasChanged = !disc_.empty();

        for (Drive& disc : disc_)
            static_cast<KernelVolume&>(*disc.volume).markAsRemoved(); // a panel may still show it

        retire(disc_);

        if (lastTrayState_ != 0) {
            // Makes the kernel forget the previous disc.
            ANSI_STRING device;
            RtlInitAnsiString(&device, DISC_DEVICE);
            IoDismountVolumeByName(&device);
        }

        lastTrayState_ = trayState;
        lastTrayChanges_ = trayChanges;
        discAttemptsLeft_ = trayState == TRAY_WITH_DISC ? DISC_ATTEMPTS : 0;
    }

    if (discAttemptsLeft_ > 0 && GetTickCount() - lastDiscAttempt_ >= DISC_INTERVAL_MS) {
        --discAttemptsLeft_;
        lastDiscAttempt_ = GetTickCount();

        Drive drive;
        if (openKernelDrive(DISC_DEVICE, "D:", "Disc", drive) == Status::Ok) {
            discAttemptsLeft_ = 0;
            drive.hasSpace = false; // a pressed disc is always full
            disc_.push_back(std::move(drive));
            hasChanged = true;
        }
    }

    return hasChanged;
}

void DriveManager::refreshUsbUnits()
{
    bool hasChanged = false;
    for (auto unit = usbUnits_.begin(); unit != usbUnits_.end();) {
        // A device can go at any moment. Its units are only forgotten after refreshMedium() has seen that.
        const bool isGone = !unit->transport->isAttached();
        hasChanged |= refreshMedium(*unit);
        unit = isGone ? usbUnits_.erase(unit) : unit + 1;
    }

    if (hasChanged)
        publish(); // before new devices are opened, each of which may be slow

    for (const std::shared_ptr<UsbTransport>& transport : UsbTransport::attachedDevices()) {
        const bool isKnown = std::any_of(usbUnits_.begin(), usbUnits_.end(),
                                         [&transport](const UsbUnit& unit) { return unit.transport == transport; });
        if (isKnown)
            continue;

        const uint8_t unitCount = transport->unitCount();
        for (uint8_t i = 0; i < unitCount; ++i) {
            UsbUnit& unit = usbUnits_.emplace_back();
            unit.transport = transport;
            unit.unit = i;
            openUnit(unit);
        }

        publish();
    }
}

// Notices devices that are unplugged, cards that are put into or taken out of a
// card reader, and drives that have become ready.
bool DriveManager::refreshMedium(UsbUnit& unit)
{
    if (unit.state != UsbUnit::State::Settled) {
        const UsbUnit::State previous = unit.state;
        openUnit(unit);
        return unit.state != previous;
    }

    Status presence = unit.transport->isAttached() ? Status::Ok : Status::DeviceRemoved;
    if (presence == Status::Ok && unit.disk)
        presence = unit.disk->checkPresence();

    if (presence == Status::Ok)
        return false;

    const bool hadDrives = !unit.drives.empty();
    retire(unit.drives);
    unit.disk = nullptr;

    if (presence == Status::IoError)
        addBrokenDrive(unit);
    else
        unit.state = UsbUnit::State::Empty;

    return hadDrives || !unit.drives.empty();
}

// Shows that something is plugged in that does not work. It is left alone until it is unplugged.
void DriveManager::addBrokenDrive(UsbUnit& unit)
{
    Drive drive;
    drive.name = unusedUsbName();
    drive.description = "USB drive";
    drive.format = "Not responding";
    drive.status = Status::IoError;
    drive.usbDevice = unit.transport->id();
    unit.drives.push_back(std::move(drive));
}

// Counting the free space of a large drive can take several seconds over USB, so
// drives are shown before that. Those with NTFS are counted in small steps.
// Returns whether there are steps left.
bool DriveManager::measureNewDrives()
{
    bool hasMoreSteps = false;
    for (UsbUnit& unit : usbUnits_) {
        if (!unit.needsMeasuring)
            continue;

        unit.needsMeasuring = false;
        for (Drive& drive : unit.drives) {
            if (drive.volume && !drive.hasSpace) {
                drive.refreshSpace();
                unit.needsMeasuring |= !drive.space.isComplete;
            }
        }

        if (unit.needsMeasuring)
            hasMoreSteps = true;
        else
            publish();
    }

    return hasMoreSteps;
}

// Does not wait for a drive that is still starting, so that the others can be used meanwhile.
void DriveManager::openUnit(UsbUnit& unit)
{
    using State = UsbUnit::State;
    const Status opened = UsbDisk::open(unit.transport, unit.unit, unit.disk);
    if (opened == Status::NotReady) {
        if (unit.state != State::GettingReady)
            unit.gettingReadySince = GetTickCount();

        unit.state = State::GettingReady;

        if (GetTickCount() - unit.gettingReadySince < READY_TIMEOUT_MS)
            return;
    }

    const bool isEmpty = opened == Status::NotFound || opened == Status::DeviceRemoved;
    unit.state = isEmpty ? State::Empty : State::Settled;

    if (opened == Status::Ok) {
        unit.diskId = ++lastDiskId_;
        addPartitions(unit);
    } else if (opened == Status::IoError || opened == Status::NotReady)
        addBrokenDrive(unit);
}

// The drives get `formerNames` as far as there are enough of them, and new names otherwise.
void DriveManager::addPartitions(UsbUnit& unit, const std::vector<std::string>& formerNames)
{
    // Before the partitions are opened, so that everything that is known about them belongs to the same medium.
    std::vector<Partition> partitions;
    PartitionScheme scheme;
    (void)findPartitions(*unit.disk, partitions, scheme); // openDrives() repeats it, and deals with errors
    for (const Partition& partition : partitions) {
        // File systems have a serial number in their first sector. FAT32 counts its free space in the next one.
        unit.disk->rememberSectors({partition.firstSector, partition.firstSector + 1});
    }

    unit.access = std::make_shared<DetachableDevice>(unit.disk);
    for (Drive& drive : openDrives(unit.access, unit.disk->productName())) {
        const size_t index = unit.drives.size();
        drive.name = index < formerNames.size() ? formerNames[index] : unusedUsbName();
        drive.usbDevice = unit.transport->id();
        drive.disk.id = unit.diskId;
        unit.drives.push_back(std::move(drive));
    }

    unit.needsMeasuring = true;
}

// Names stay with a drive for as long as it is plugged in.
std::string DriveManager::unusedUsbName() const
{
    for (int number = 1;; ++number) {
        const std::string name = "USB" + std::to_string(number) + ":";
        const bool isTaken = std::any_of(usbUnits_.begin(), usbUnits_.end(), [&name](const UsbUnit& unit) {
            return std::any_of(unit.drives.begin(), unit.drives.end(),
                               [&name](const Drive& drive) { return drive.name == name; });
        });
        if (!isTaken)
            return name;
    }
}

void DriveManager::retire(std::vector<Drive>& drives)
{
    for (Drive& drive : drives) {
        if (drive.volume)
            retiredVolumes_.push_back(std::move(drive.volume));
    }

    drives.clear();
}

void DriveManager::publish()
{
    std::vector<Drive> drives = disc_;
    std::set<uint32_t> settledDevices;
    for (const UsbUnit& unit : usbUnits_) {
        drives.insert(drives.end(), unit.drives.begin(), unit.drives.end());
        settledDevices.insert(unit.transport->id());
    }

    // Afterwards, because the units of a device share its id, and all of them have to be settled.
    for (const UsbUnit& unit : usbUnits_) {
        if (unit.state == UsbUnit::State::GettingReady)
            settledDevices.erase(unit.transport->id());
    }

    std::lock_guard<std::mutex> lock(mutex_);
    otherDrives_ = std::move(drives);
    settledDevices_ = std::move(settledDevices);
    ++revision_;
}
