// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/fat_volume.h"

#include "core/arithmetic.h"
#include "core/byte_order.h"
#include "core/path.h"

extern "C" {
#include "diskio.h"
}

#include <algorithm>
#include <cstring>
#include <iterator>

namespace {

// ---- Bridge between FatFs drive numbers and block devices -------------------

struct DriveSlot {
    BlockDevice* device = nullptr;
    Status lastError = Status::Ok; // FatFs only passes on "it failed"
    bool hasNewWrites = false;     // since the last CTRL_SYNC
    bool hasLostWrites = false;    // some of these did not reach the disk
};

DriveSlot driveSlots[FF_VOLUMES];

// While set, FatFs stamps files with this time instead of the current one.
const DateTime* stampOverride = nullptr;

// Returns FF_VOLUMES if there is none.
int findFreeSlot()
{
    const auto isFree = [](const DriveSlot& slot) { return slot.device == nullptr; };
    return int(std::find_if(std::begin(driveSlots), std::end(driveSlots), isFree) - driveSlots);
}

DRESULT recordResult(DriveSlot& slot, Status status)
{
    if (status == Status::Ok)
        return RES_OK;

    slot.lastError = status;

    // This goes for reading, too. The device below holds writes back, so what has failed may be an earlier write.
    slot.hasLostWrites |= slot.hasNewWrites;
    return RES_ERROR;
}

} // namespace

extern "C" DSTATUS disk_status(BYTE drive)
{
    const BlockDevice* device = driveSlots[drive].device;
    if (!device)
        return STA_NOINIT;

    return device->isWritable() ? 0 : STA_PROTECT;
}

extern "C" DSTATUS disk_initialize(BYTE drive)
{
    return disk_status(drive);
}

extern "C" DRESULT disk_read(BYTE drive, BYTE* buffer, LBA_t sector, UINT count)
{
    DriveSlot& slot = driveSlots[drive];
    return recordResult(slot, slot.device->read(sector, count, buffer));
}

extern "C" DRESULT disk_write(BYTE drive, const BYTE* buffer, LBA_t sector, UINT count)
{
    DriveSlot& slot = driveSlots[drive];
    if (slot.hasLostWrites)
        return RES_ERROR; // FatFs ignores some errors, but its later writes make no sense without the lost ones

    slot.hasNewWrites = true;
    return recordResult(slot, slot.device->write(sector, count, buffer));
}

extern "C" DRESULT disk_ioctl(BYTE drive, BYTE command, void* buffer)
{
    DriveSlot& slot = driveSlots[drive];

    switch (command) {
    case CTRL_SYNC: // FatFs asks for this before it reports that a change was made
        if (slot.hasLostWrites || recordResult(slot, slot.device->flush()) != RES_OK)
            return RES_ERROR;

        slot.hasNewWrites = false;
        return RES_OK;
    case GET_SECTOR_SIZE:  *static_cast<WORD*>(buffer) = WORD(slot.device->sectorSize()); return RES_OK;
    case GET_SECTOR_COUNT: *static_cast<LBA_t*>(buffer) = slot.device->sectorCount(); return RES_OK;
    default:               return RES_PARERR;
    }
}

extern "C" DWORD get_fattime()
{
    const PackedDateTime packed = packDateTime(stampOverride ? *stampOverride : currentDateTime(), FAT_FIRST_YEAR);
    return DWORD(packed.date) << 16 | packed.time;
}

namespace {

// ---- Helpers ----------------------------------------------------------------

// FatFs stops reading a path at a control character, takes '\\' for a separator, too, and leaves out dots and spaces at
// the end of a name. Healthy drives have no such names. See path::isUsableName().
bool canFatFsFind(const std::string& name)
{
    const bool isCutOff = std::any_of(name.begin(), name.end(), [](char c) { return uint8_t(c) < ' ' || c == '\\'; });
    return path::isUsableName(name) && !isCutOff && name.back() != '.' && name.back() != ' ';
}

Entry describeEntry(const FILINFO& info)
{
    Entry entry;
    entry.name = canFatFsFind(info.fname) ? info.fname : info.altname; // the short name for old programs, if any
    entry.isFolder = info.fattrib & AM_DIR;
    entry.size = entry.isFolder ? 0 : info.fsize;
    entry.modified = unpackDateTime({info.fdate, info.ftime}, FAT_FIRST_YEAR);
    entry.attributes = Attributes::fromBits(info.fattrib);
    return entry;
}

FRESULT changeAttributes(const std::string& drivePath, const Attributes& attributes)
{
    return f_chmod(drivePath.c_str(), attributes.toBits(), Attributes::ALL_BITS);
}

class FatFileReader final : public FileReader {
public:
    FatFileReader(FatVolume& volume) : volume_(volume) {}
    ~FatFileReader() override { f_close(&file_); }

    FRESULT open(const std::string& drivePath)
    {
        const FRESULT result = f_open(&file_, drivePath.c_str(), FA_READ);
        if (result == FR_OK) {
            size_ = remaining_ = f_size(&file_);

            // Makes FatFs treat the last sector as a full one. Otherwise it would read that sector
            // separately, which takes as long as moving another 4 KB.
            file_.obj.objsize = roundUp(size_, file_.obj.fs->ssize);
        }

        return result;
    }

    uint64_t size() const override { return size_; }

    Status read(void* buffer, uint32_t capacity, uint32_t& bytesRead) override
    {
        UINT count = 0;
        const FRESULT result = f_read(&file_, buffer, capacity, &count);

        bytesRead = uint32_t(std::min<uint64_t>(count, remaining_));
        remaining_ -= bytesRead;
        return volume_.toStatus(result);
    }

private:
    FatVolume& volume_;
    FIL file_ = {};
    uint64_t size_ = 0;
    uint64_t remaining_ = 0;
};

class FatFileWriter final : public FileWriter {
public:
    FatFileWriter(FatVolume& volume, std::string drivePath)
        : volume_(volume), drivePath_(std::move(drivePath)), lostWriteCountBefore_(volume.lostWriteCount())
    {}

    ~FatFileWriter() override
    {
        if (!isOpen_ || isCommitted_)
            return;

        // The folder does not know the clusters of the file until it is closed. So its name goes first, and whatever
        // fails, there is never a file with clusters that count as free.
        const Status removed = volume_.toStatus(f_unlink(drivePath_.c_str()));
        if (removed == Status::Ok && !hasUncertainClusters())
            (void)volume_.toStatus(f_rmclusters(&file_));
    }

    FRESULT open()
    {
        const FRESULT result = f_open(&file_, drivePath_.c_str(), FA_WRITE | FA_CREATE_NEW);
        isOpen_ = result == FR_OK;
        return result;
    }

    Status write(const void* data, uint32_t size) override
    {
        UINT written = 0;
        const FRESULT result = f_write(&file_, data, size, &written);
        if (result != FR_OK)
            return volume_.toStatus(result);

        return written == size ? Status::Ok : Status::DiskFull;
    }

    Status commit(const DateTime& modified, const Attributes& attributes) override
    {
        // Closing stamps the file. Setting the time afterwards would cost
        // several more writes per file.
        stampOverride = modified.isKnown() ? &modified : nullptr;
        const FRESULT closed = f_close(&file_);
        stampOverride = nullptr;

        if (closed != FR_OK)
            return volume_.toStatus(closed);

        if (!(attributes == Attributes())) {
            if (const FRESULT result = changeAttributes(drivePath_, attributes); result != FR_OK)
                return volume_.toStatus(result);
        }

        isCommitted_ = true;
        return Status::Ok;
    }

private:
    // On exFAT, the clusters of a scattered file are a list in the table, where old lists of deleted files remain. If a
    // write was lost, the list may continue with one of those and lead through clusters that belong to other files by
    // now. Then the file's own ones stay in use until the drive is checked on a PC.
    bool hasUncertainClusters() const
    {
        const bool isContiguous = file_.obj.stat == 2;
        return volume_.isExFat() && !isContiguous && volume_.lostWriteCount() != lostWriteCountBefore_;
    }

    FatVolume& volume_;
    std::string drivePath_;
    uint32_t lostWriteCountBefore_;
    FIL file_ = {};
    bool isOpen_ = false;
    bool isCommitted_ = false;
};

} // namespace

// ---- Mounting ---------------------------------------------------------------

Status FatVolume::mount(std::shared_ptr<BlockDevice> device, std::unique_ptr<Volume>& volume)
{
    const int driveNumber = findFreeSlot();
    if (driveNumber == FF_VOLUMES)
        return Status::OutOfMemory;

    std::unique_ptr<FatVolume> fat(new FatVolume(std::move(device), driveNumber));
    const std::string drive = fat->drivePath("");

    constexpr BYTE MOUNT_NOW = 1;
    if (const FRESULT result = f_mount(&fat->fileSystem_, drive.c_str(), MOUNT_NOW); result != FR_OK)
        return fat->toStatus(result);

    char label[64] = {};
    if (const FRESULT result = f_getlabel(drive.c_str(), label, nullptr); result != FR_OK)
        return fat->toStatus(result);

    fat->label_ = label;
    volume = std::move(fat);
    return Status::Ok;
}

FatVolume::FatVolume(std::shared_ptr<BlockDevice> device, int driveNumber)
    : device_(std::move(device)), driveNumber_(driveNumber)
{
    driveSlots[driveNumber_].device = device_.get();
}

FatVolume::~FatVolume()
{
    f_unmount(drivePath("").c_str());
    driveSlots[driveNumber_] = {};
}

// ---- Formatting -------------------------------------------------------------

namespace {

// Completes the boot sector of FAT32 and its backup while they are written. FatFs leaves two fields empty.
class BootSectorCompleter final : public BlockDevice {
public:
    BootSectorCompleter(BlockDevice& volume, const FatVolume::FormatOptions& options)
        : volume_(volume), options_(options)
    {}

    uint32_t sectorSize() const override { return volume_.sectorSize(); }
    uint64_t sectorCount() const override { return volume_.sectorCount(); }
    bool isWritable() const override { return volume_.isWritable(); }
    Status read(uint64_t sector, uint32_t count, void* buffer) override { return volume_.read(sector, count, buffer); }
    Status flush() override { return volume_.flush(); }

    Status write(uint64_t sector, uint32_t count, const void* buffer) override
    {
        constexpr uint64_t BACKUP_SECTOR = 6;
        constexpr size_t PRECEDING_SECTORS_OFFSET = 28;
        constexpr size_t LABEL_OFFSET = 71;
        constexpr size_t LABEL_LENGTH = 11; // padded with spaces

        if (sector != 0 && sector != BACKUP_SECTOR)
            return volume_.write(sector, count, buffer);

        const auto* const bytes = static_cast<const uint8_t*>(buffer);
        std::vector<uint8_t> completed(bytes, bytes + size_t(count) * sectorSize());

        writeLittleEndian<uint32_t>(&completed[PRECEDING_SECTORS_OFFSET], options_.precedingSectors);
        std::memset(&completed[LABEL_OFFSET], ' ', LABEL_LENGTH);
        std::memcpy(&completed[LABEL_OFFSET], options_.label.data(), std::min(options_.label.size(), LABEL_LENGTH));

        return volume_.write(sector, count, completed.data());
    }

private:
    BlockDevice& volume_;
    const FatVolume::FormatOptions& options_;
};

} // namespace

Status FatVolume::format(BlockDevice& device, const FormatOptions& options)
{
    constexpr uint32_t DATA_ALIGNMENT = 1024 * 1024; // flash memory is erased in large blocks
    constexpr UINT BUFFER_BYTES = 64 * 1024;

    const int driveNumber = findFreeSlot();
    if (driveNumber == FF_VOLUMES)
        return Status::OutOfMemory;

    BootSectorCompleter completer(device, options);
    DriveSlot& slot = driveSlots[driveNumber];
    slot.device = options.isExFat ? &device : &completer;

    MKFS_PARM parameters = {};
    // FM_SFD: the whole device, without a partition table.
    parameters.fmt = BYTE((options.isExFat ? FM_EXFAT : FM_FAT32) | FM_SFD);
    parameters.n_fat = 2; // copies of the table of FAT32
    parameters.align = DATA_ALIGNMENT / device.sectorSize();
    parameters.au_size = options.bytesPerCluster;

    // f_mkfs() writes some bytes that it has not set, so they have to be zero.
    std::vector<uint8_t> buffer(BUFFER_BYTES);
    stampOverride = &options.now; // the serial number comes from the time
    const FRESULT result = f_mkfs((std::to_string(driveNumber) + ":").c_str(), &parameters, buffer.data(),
                                  BUFFER_BYTES);
    stampOverride = nullptr;

    const Status deviceError = slot.lastError; // FatFs overlooks some of them
    slot = {};

    if (deviceError != Status::Ok)
        return deviceError;

    switch (result) {
    case FR_OK:              return Status::Ok;
    case FR_WRITE_PROTECTED: return Status::ReadOnly;
    default:                 return Status::Unsupported;
    }
}

Status FatVolume::setLabel(const std::string& label)
{
    const Status status = toStatus(f_setlabel(drivePath(label).c_str()));
    if (status == Status::Ok)
        label_ = label;

    return status;
}

// ---- Public operations ------------------------------------------------------

const char* FatVolume::fileSystemName() const
{
    switch (fileSystem_.fs_type) {
    case FS_FAT12: return "FAT12";
    case FS_FAT16: return "FAT16";
    case FS_FAT32: return "FAT32";
    default:       return "exFAT";
    }
}

uint64_t FatVolume::maxFileSize() const
{
    return isExFat() ? INT64_MAX : UINT32_MAX;
}

Status FatVolume::querySpace(SpaceInfo& space)
{
    DWORD freeClusters = 0;
    FATFS* fileSystem = nullptr;
    if (const FRESULT result = f_getfree(drivePath("").c_str(), &freeClusters, &fileSystem); result != FR_OK)
        return toStatus(result);

    constexpr DWORD RESERVED_CLUSTERS = 2; // cluster numbers start at 2
    space.totalBytes = uint64_t(fileSystem->n_fatent - RESERVED_CLUSTERS) * bytesPerCluster();
    space.freeBytes = uint64_t(freeClusters) * bytesPerCluster();
    return Status::Ok;
}

Status FatVolume::list(const std::string& folder, std::vector<Entry>& entries)
{
    entries.clear();

    DIR directory;
    FRESULT result = f_opendir(&directory, drivePath(folder).c_str());
    if (result != FR_OK)
        return toStatus(result);

    FILINFO info;
    while ((result = f_readdir(&directory, &info)) == FR_OK && info.fname[0] != '\0') {
        Entry entry = describeEntry(info);
        if (canFatFsFind(entry.name))
            entries.push_back(std::move(entry));
    }

    f_closedir(&directory);
    return toStatus(result);
}

Status FatVolume::stat(const std::string& path, Entry& entry)
{
    entry = {};
    if (path::isRoot(path)) {
        entry.isFolder = true;
        return Status::Ok;
    }

    FILINFO info;
    const FRESULT result = f_stat(drivePath(path).c_str(), &info);
    if (result != FR_OK)
        return toStatus(result);

    entry = describeEntry(info);
    entry.allocatedBytes = roundUp(entry.size, bytesPerCluster());
    return Status::Ok;
}

Status FatVolume::openFile(const std::string& path, std::unique_ptr<FileReader>& reader)
{
    auto file = std::make_unique<FatFileReader>(*this);
    if (const FRESULT result = file->open(drivePath(path)); result != FR_OK)
        return toStatus(result);

    reader = std::move(file);
    return Status::Ok;
}

Status FatVolume::createFile(const std::string& path, uint64_t expectedSize, std::unique_ptr<FileWriter>& writer)
{
    if (!isWritable())
        return Status::ReadOnly;
    if (!isLegalName(path::nameOf(path), WINDOWS_NAME_RULES))
        return Status::InvalidName;
    if (const Status status = checkRoomFor(expectedSize); status != Status::Ok)
        return status;

    auto file = std::make_unique<FatFileWriter>(*this, drivePath(path));
    if (const FRESULT result = file->open(); result != FR_OK)
        return toCreationStatus(result);

    writer = std::move(file);
    return Status::Ok;
}

Status FatVolume::createFolder(const std::string& path)
{
    if (!isWritable())
        return Status::ReadOnly;
    if (!isLegalName(path::nameOf(path), WINDOWS_NAME_RULES))
        return Status::InvalidName;
    return toCreationStatus(f_mkdir(drivePath(path).c_str()));
}

Status FatVolume::remove(const std::string& path)
{
    if (!isWritable())
        return Status::ReadOnly;

    const FRESULT result = f_unlink(drivePath(path).c_str());
    if (result != FR_DENIED)
        return toStatus(result);

    // FatFs refuses protected items and folders with contents in the same way.
    Entry entry;
    if (const Status status = stat(path, entry); status != Status::Ok)
        return status;

    return entry.isFolder && !entry.attributes.readOnly ? Status::DirectoryNotEmpty : Status::AccessDenied;
}

Status FatVolume::rename(const std::string& from, const std::string& to)
{
    if (!isWritable())
        return Status::ReadOnly;
    if (!isLegalName(path::nameOf(to), WINDOWS_NAME_RULES))
        return Status::InvalidName;
    if (path::isInside(to, from))
        return Status::IntoItself;

    const auto tryRename = [&] { return f_rename(drivePath(from).c_str(), drivePath(to).c_str()); };
    FRESULT result = tryRename();
    if (result == FR_EXIST && removeSecondName(from, to)) // a drive that fails twice in a row can leave one
        result = tryRename();

    const Status status = toCreationStatus(result);

    if (result == FR_DISK_ERR)
        (void)removeSecondName(from, to);

    return status;
}

Status FatVolume::setAttributes(const std::string& path, const Attributes& attributes)
{
    if (!isWritable())
        return Status::ReadOnly;
    return toStatus(changeAttributes(drivePath(path), attributes));
}

// FatFs does this itself at the end of every change, unless the change fails.
Status FatVolume::settle()
{
    if (!driveSlots[driveNumber_].hasNewWrites)
        return Status::Ok;
    return toStatus(disk_ioctl(BYTE(driveNumber_), CTRL_SYNC, nullptr) == RES_OK ? FR_OK : FR_DISK_ERR);
}

// ---- Helpers ----------------------------------------------------------------

// If the drive fails while an item is renamed, the item may have two names. Deleting one of them later
// would free the clusters of both, so the new name is taken away without them.
bool FatVolume::removeSecondName(const std::string& path, const std::string& secondPath)
{
    return toStatus(f_rmsecond(drivePath(path).c_str(), drivePath(path::parentOf(secondPath)).c_str())) == Status::Ok;
}

uint32_t FatVolume::bytesPerCluster() const
{
    return uint32_t(fileSystem_.csize) * device_->sectorSize();
}

std::string FatVolume::drivePath(const std::string& path) const
{
    return std::to_string(driveNumber_) + ":" + path;
}

// FatFs would write a changed sector of its tables later, although others are missing on the disk.
// What was allocated or freed last is uncertain as well, so the free space has to be counted again.
void FatVolume::dropTables()
{
    driveSlots[driveNumber_].hasNewWrites = false;
    driveSlots[driveNumber_].hasLostWrites = false;

    fileSystem_.wflag = 0;
    fileSystem_.winsect = LBA_t(-1);
    fileSystem_.free_clst = UINT32_MAX;

    ++lostWriteCount_;
}

Status FatVolume::toCreationStatus(FRESULT result)
{
    if (result != FR_DENIED)
        return toStatus(result);

    SpaceInfo space;
    if (const Status status = querySpace(space); status != Status::Ok)
        return status;

    // A new folder needs a cluster of its own, and maybe one more for its name.
    return space.freeBytes < 2 * uint64_t(bytesPerCluster()) ? Status::DiskFull : Status::DirectoryFull;
}

Status FatVolume::toStatus(FRESULT result)
{
    if (driveSlots[driveNumber_].hasLostWrites) {
        dropTables();

        if (result == FR_OK)
            result = FR_DISK_ERR; // FatFs overlooks it if the second copy of a table cannot be written
    }

    switch (result) {
    case FR_OK:        return Status::Ok;
    case FR_DISK_ERR:
    case FR_NOT_READY: {
        const Status deviceError = driveSlots[driveNumber_].lastError;
        return deviceError == Status::Ok ? Status::IoError : deviceError;
    }
    case FR_NO_FILE:
    case FR_NO_PATH:         return Status::NotFound;
    case FR_INVALID_NAME:    return Status::InvalidName;
    case FR_EXIST:           return Status::AlreadyExists;
    case FR_DENIED:
    case FR_LOCKED:          return Status::AccessDenied;
    case FR_WRITE_PROTECTED: return Status::ReadOnly;
    case FR_NO_FILESYSTEM:   return Status::Unsupported;
    case FR_NOT_ENOUGH_CORE: return Status::OutOfMemory;
    default:                 return Status::Corrupt;
    }
}
