// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/ntfs_volume.h"

#include "core/arithmetic.h"
#include "core/path.h"
#include "core/text.h"

#include <algorithm>
#include <cstring>
#include <numeric>

#include "core/ntfs_library.h"

namespace {

// Work that Windows has begun or planned, and that has to be finished before anybody else changes the volume.
constexpr uint32_t UNFINISHED_WORK = VOLUME_IS_DIRTY | VOLUME_RESIZE_LOG_FILE | VOLUME_UPGRADE_ON_MOUNT
                                   | VOLUME_DELETE_USN_UNDERWAY | VOLUME_CHKDSK_UNDERWAY;

constexpr uint64_t MAX_CLUSTERS = UINT32_MAX; // of one file, as in Windows
constexpr uint64_t BYTES_PER_PIECE = 8;       // at most, in the list of a file's pieces

struct AttributeCloser {
    void operator()(ntfs_attr* attribute) const { ntfs_attr_close(attribute); }
};

using Attribute = std::unique_ptr<ntfs_attr, AttributeCloser>;

struct SearchCloser {
    void operator()(ntfs_attr_search_ctx* search) const { ntfs_attr_put_search_ctx(search); }
};

using Search = std::unique_ptr<ntfs_attr_search_ctx, SearchCloser>;

Status explainFailure(NtfsDevice& device)
{
    const Status diskError = device.takeError();

    switch (errno) {
    case ENOTDIR:    return Status::NotFound;
    case ENOTEMPTY:  return Status::DirectoryNotEmpty;
    case ENOSPC:     return Status::DiskFull;
    case ERANGE:     return Status::FileTooLarge;
    case EACCES:     return Status::AccessDenied; // encrypted
    case ENOMEM:     return Status::OutOfMemory;
    case EOPNOTSUPP: return Status::Unsupported;
    default:         return diskError == Status::Ok ? Status::Corrupt : diskError;
    }
}

Attribute openData(ntfs_inode* file)
{
    return Attribute(ntfs_attr_open(file, AT_DATA, AT_UNNAMED, 0));
}

bool isFolder(const ntfs_inode* inode)
{
    return inode->mrec->flags & MFT_RECORD_IS_DIRECTORY;
}

// Whether a folder only points to another one, as opposed to other uses of "reparse points".
bool isLink(ntfs_inode* folder)
{
    if (!(folder->flags & FILE_ATTR_REPARSE_POINT))
        return false;

    le32 tag = 0;
    const Attribute reparsePoint(ntfs_attr_open(folder, AT_REPARSE_POINT, AT_UNNAMED, 0));
    return !reparsePoint || ntfs_attr_pread(reparsePoint.get(), 0, sizeof tag, &tag) != sizeof tag
        || (tag & IO_REPARSE_TAG_IS_ALIAS);
}

void updateTimes(ntfs_inode* inode, int which)
{
    ntfs_inode_update_times(inode, ntfs_time_update_flags(which));
}

void changeAttributes(ntfs_inode* inode, const Attributes& attributes)
{
    const uint32_t otherFlags = uint32_t(inode->flags) & ~uint32_t(Attributes::ALL_BITS);
    inode->flags = FILE_ATTR_FLAGS(otherFlags | attributes.toBits());
    updateTimes(inode, NTFS_UPDATE_CTIME); // this also has the flags saved
}

// The next name of the item that is searched, or null after the last one.
const FILE_NAME_ATTR* findNextName(const Search& search)
{
    if (!search || ntfs_attr_lookup(AT_FILE_NAME, AT_UNNAMED, 0, CASE_SENSITIVE, 0, nullptr, 0, search.get()) != 0)
        return nullptr;

    const auto* const attribute = reinterpret_cast<const uint8_t*>(search->attr);
    return reinterpret_cast<const FILE_NAME_ATTR*>(attribute + search->attr->value_offset);
}

// Copies them, because the record of a name may be at an odd address.
std::vector<uint16_t> charactersOf(const FILE_NAME_ATTR& name)
{
    std::vector<uint16_t> characters(name.file_name_length);
    std::memcpy(characters.data(), name.file_name, characters.size() * sizeof(uint16_t));
    return characters;
}

// How the name by which `item` was found in `folder` is really spelled there.
std::vector<uint16_t> storedName(ntfs_inode* item, const ntfs_inode* folder, const std::string& name)
{
    const std::vector<uint16_t> wanted = text::toUtf16(name);
    std::vector<uint16_t> similar = wanted;

    const Search search(ntfs_attr_get_search_ctx(item, nullptr));
    while (const FILE_NAME_ATTR* const stored = findNextName(search)) {
        if (MREF(stored->parent_directory) != folder->mft_no)
            continue;

        std::vector<uint16_t> candidate = charactersOf(*stored);
        if (candidate == wanted)
            return candidate;

        if (ntfs_names_are_equal(candidate.data(), candidate.size(), wanted.data(), wanted.size(), IGNORE_CASE,
                                 item->vol->upcase, item->vol->upcase_len))
            similar = std::move(candidate);
    }

    return similar;
}

// Whether a file has other names than the one by which it was found, not counting the short
// one for old programs. Then removing it only takes that name away.
bool hasSeveralNames(ntfs_inode* file)
{
    int count = 0;
    const Search search(ntfs_attr_get_search_ctx(file, nullptr));
    while (const FILE_NAME_ATTR* const name = findNextName(search))
        count += name->file_name_type != FILE_NAME_DOS;

    return count > 1;
}

// The space for a file's contents, which is less than their size if they are compressed.
uint64_t allocatedBytes(ntfs_inode* file)
{
    const Attribute data = openData(file);
    const bool isInRecord = !data || !NAttrNonResident(data.get()); // as with most small files
    return isInRecord ? 0 : uint64_t(file->allocated_size);
}

// Called by the library for every name in a folder. The volume has to be case-sensitive.
int addEntry(void* entries, const ntfschar* name, int length, int nameType, s64, MFT_REF reference, unsigned)
{
    if (length == 0)
        return 0; // damaged

    const bool isFolderItselfOrParent = length <= 2 && name[0] == '.' && name[length - 1] == '.';
    const bool isPartOfFileSystem = MREF(reference) < FILE_first_user;
    const bool isSecondName = nameType == FILE_NAME_DOS; // a short one for old programs
    if (isFolderItselfOrParent || isPartOfFileSystem || isSecondName)
        return 0;

    // The name is part of the folder's record about the item. (Only while the volume is
    // case-sensitive, otherwise it is a copy.) What else is in there saves opening every item.
    const auto* const record = reinterpret_cast<const FILE_NAME_ATTR*>(reinterpret_cast<const uint8_t*>(name)
                                                                       - offsetof(FILE_NAME_ATTR, file_name));
    const std::vector<uint16_t> characters = charactersOf(*record);

    Entry entry;
    entry.name = text::fromUtf16(characters.data(), characters.size());
    entry.isFolder = record->file_attributes & FILE_ATTR_I30_INDEX_PRESENT;
    entry.size = entry.isFolder ? 0 : record->data_size;
    entry.modified = fromFileTime(record->last_data_change_time);
    entry.attributes = Attributes::fromBits(record->file_attributes);

    if (path::isUsableName(entry.name))
        static_cast<std::vector<Entry>*>(entries)->push_back(std::move(entry));

    return 0;
}

// Looks up names without regard to upper and lower case for as long as it exists.
class CaseInsensitive {
public:
    explicit CaseInsensitive(ntfs_volume* volume) : volume_(volume) { NVolClearCaseSensitive(volume_); }
    ~CaseInsensitive() { NVolSetCaseSensitive(volume_); }
    CaseInsensitive(const CaseInsensitive&) = delete;
    CaseInsensitive& operator=(const CaseInsensitive&) = delete;

private:
    ntfs_volume* volume_;
};

} // namespace

// ---- Files ------------------------------------------------------------------

class NtfsFileReader final : public FileReader {
public:
    NtfsFileReader(NtfsVolume& volume, NtfsVolume::Inode file)
        : volume_(volume), library_(volume.volume_), file_(std::move(file))
    {}

    Status open()
    {
        errno = 0;
        data_ = openData(file_.get());
        return data_ ? Status::Ok : volume_.failure();
    }

    uint64_t size() const override { return uint64_t(data_->data_size); }

    Status read(void* buffer, uint32_t capacity, uint32_t& bytesRead) override
    {
        bytesRead = 0;
        errno = 0;
        const s64 count = ntfs_attr_pread(data_.get(), position_, capacity, buffer);
        if (count < 0)
            return volume_.failure();

        position_ += count;
        bytesRead = uint32_t(count);
        return Status::Ok;
    }

private:
    NtfsVolume& volume_;
    std::shared_ptr<ntfs_volume> library_; // has to exist for as long as the file is open
    NtfsVolume::Inode file_;
    Attribute data_;
    s64 position_ = 0;
};

// From the moment it exists until the file is finished, everything is one change. An unfinished
// file is saved as it is and then removed by a second change.
class NtfsFileWriter final : public FileWriter {
public:
    NtfsFileWriter(NtfsVolume& volume, std::string path, NtfsVolume::Inode file)
        : volume_(volume), path_(std::move(path)), file_(std::move(file))
    {}

    ~NtfsFileWriter() override
    {
        if (!file_)
            return;

        data_ = nullptr;
        file_ = nullptr;

        if (volume_.finishChange(Status::Ok) == Status::Ok)
            (void)volume_.remove(path_); // if this fails, the volume accepts no more changes, or the drive has a defect
    }

    // Claims the space for the whole file at once, which keeps the file in few pieces.
    Status open(uint64_t expectedSize)
    {
        errno = 0;
        data_ = openData(file_.get());
        return data_ ? resize(expectedSize) : volume_.changeFailure();
    }

    Status write(const void* data, uint32_t size) override
    {
        if (size == 0)
            return Status::Ok; // `data` may be null then, which the library does not accept

        const uint64_t end = uint64_t(position_) + size;
        if (end > uint64_t(data_->data_size)) {
            // More than was expected. This is not left to the library, which would change the
            // tables of the volume below, where everything goes straight to the disk.
            if (const Status status = volume_.findSpace(size); status != Status::Ok)
                return status;
            if (const Status status = resize(end); status != Status::Ok)
                return status;
        }

        volume_.device_.setWritingContents(true);
        errno = 0;
        const s64 count = ntfs_attr_pwrite(data_.get(), position_, size, data);
        volume_.device_.setWritingContents(false);

        if (count != s64(size))
            return volume_.changeFailure();

        position_ += count;
        return volume_.checkWritable();
    }

    Status commit(const DateTime& modified, const Attributes& attributes) override
    {
        if (const Status status = resize(uint64_t(position_)); status != Status::Ok)
            return status;

        data_ = nullptr;

        updateTimes(file_.get(), NTFS_UPDATE_AMCTIME);
        if (modified.isKnown())
            file_->last_data_change_time = toFileTime(modified);

        changeAttributes(file_.get(), attributes);
        file_ = nullptr;
        return volume_.finishChange(Status::Ok);
    }

private:
    // Claims or frees space. Does nothing if the size is right.
    Status resize(uint64_t size)
    {
        errno = 0;
        return ntfs_attr_truncate_solid(data_.get(), s64(size)) == 0 ? Status::Ok : volume_.changeFailure();
    }

    NtfsVolume& volume_;
    std::string path_;
    NtfsVolume::Inode file_; // empty once the file is finished
    Attribute data_;
    s64 position_ = 0;
};

// ---- Mounting ---------------------------------------------------------------

Status NtfsVolume::mount(std::shared_ptr<BlockDevice> device, std::unique_ptr<Volume>& volume)
{
    if (device->sectorSize() > BlockCache::BLOCK_BYTES)
        return Status::Unsupported;

    std::unique_ptr<NtfsVolume> ntfs(new NtfsVolume(std::move(device)));
    if (const Status status = ntfs->load(); status != Status::Ok)
        return status;

    const bool isUnfinished = NVolReadOnly(ntfs->volume_) || (ntfs->volume_->flags & UNFINISHED_WORK);
    if (ntfs->isWritable() && isUnfinished) {
        const Status error = ntfs->device_.takeError(); // of a disk that is so broken that the signs cannot be read
        ntfs->device_.cache().refuseWrites(error == Status::Ok ? Status::NotEjected : error);
    }

    volume = std::move(ntfs);
    return Status::Ok;
}

Status NtfsVolume::load()
{
    ntfs_device* const handle = device_.createHandle();
    if (!handle)
        return Status::OutOfMemory;

    // NTFS_MNT_MAY_RDONLY makes the library look for signs that Windows has not
    // finished, and mount read-only then. It writes nothing in either case.
    errno = 0;
    ntfs_volume* const loaded = ntfs_device_mount(handle, isWritable() ? NTFS_MNT_MAY_RDONLY : NTFS_MNT_RDONLY);
    if (!loaded) {
        const Status status = failure();
        ntfs_device_free(handle);
        return status;
    }

    volume_ = std::shared_ptr<ntfs_volume>(loaded, [](ntfs_volume* volume) {
        NDevClearOpen(volume->dev); // everything has been saved, or must not be saved anymore
        ntfs_umount(volume, FALSE);
    });
    NVolClearCompression(volume_);

    // The library's own check overflows if the number of sectors in the boot sector is absurd.
    if (uint64_t(volume_->nr_clusters) > device_.cache().size() / volume_->cluster_size)
        return Status::Corrupt;

    freeSpace_.clusters.resize(size_t(volume_->nr_clusters / NTFS_PART_CLUSTERS) + 1);
    volume_->free_in_part = freeSpace_.clusters.data(); // the library keeps them up to date
    return Status::Ok;
}

void NtfsVolume::InodeCloser::operator()(ntfs_inode* inode) const
{
    NtfsDevice& device = NtfsDevice::of(inode->vol->dev);
    errno = 0;
    if (ntfs_inode_close_or_discard(inode) != 0)
        device.note(explainFailure(device)); // for finishChange()
}

// ---- Public operations ------------------------------------------------------

std::string NtfsVolume::label() const
{
    return volume_->vol_name;
}

uint64_t NtfsVolume::maxFileSize() const
{
    return MAX_CLUSTERS * volume_->cluster_size;
}

Status NtfsVolume::querySpace(SpaceInfo& space)
{
    if (!freeSpace_.isComplete()) {
        if (const Status status = countNextPart(); status != Status::Ok)
            return status;
    }

    space.totalBytes = uint64_t(volume_->nr_clusters) * volume_->cluster_size;
    space.freeBytes = freeSpace_.countedClusters() * volume_->cluster_size;
    space.isComplete = freeSpace_.isComplete();
    return Status::Ok;
}

Status NtfsVolume::list(const std::string& path, std::vector<Entry>& entries)
{
    entries.clear();
    Inode folder;
    if (const Status status = open(path, folder); status != Status::Ok)
        return status;
    if (isLink(folder.get()))
        return Status::WindowsOnly; // it would look like an empty folder

    s64 position = 0;
    errno = 0;
    return ntfs_readdir(folder.get(), &position, &entries, addEntry) == 0 ? Status::Ok : failure();
}

Status NtfsVolume::stat(const std::string& path, Entry& entry)
{
    entry = {};
    if (path::isRoot(path)) {
        entry.isFolder = true;
        return Status::Ok;
    }

    Inode folder;
    Inode item;
    if (const Status status = openWithFolder(path, folder, item); status != Status::Ok)
        return status;

    const Name name = storedName(item.get(), folder.get(), path::nameOf(path));
    entry.name = text::fromUtf16(name.data(), name.size());
    entry.isFolder = isFolder(item.get());
    entry.size = entry.isFolder ? 0 : uint64_t(item->data_size);
    entry.modified = fromFileTime(item->last_data_change_time);
    entry.attributes = Attributes::fromBits(item->flags);
    entry.allocatedBytes = entry.isFolder || hasSeveralNames(item.get()) ? 0 : allocatedBytes(item.get());
    return Status::Ok;
}

Status NtfsVolume::openFile(const std::string& path, std::unique_ptr<FileReader>& reader)
{
    Inode file;
    if (const Status status = open(path, file); status != Status::Ok)
        return status;
    if (isFolder(file.get()))
        return Status::NotFound;

    // The contents of links, and of files that Windows has compressed or moved
    // to a cloud in certain ways, are elsewhere. The file itself seems to be full of zeros.
    if (file->flags & FILE_ATTR_REPARSE_POINT)
        return Status::WindowsOnly;
    if (file->flags & FILE_ATTR_ENCRYPTED)
        return Status::AccessDenied;

    auto opened = std::make_unique<NtfsFileReader>(*this, std::move(file));
    if (const Status status = opened->open(); status != Status::Ok)
        return status;

    reader = std::move(opened);
    return Status::Ok;
}

Status NtfsVolume::createFile(const std::string& path, uint64_t expectedSize, std::unique_ptr<FileWriter>& writer)
{
    if (!isWritable())
        return checkWritable();
    if (expectedSize > maxFileSize())
        return Status::FileTooLarge;
    if (const Status status = findSpace(expectedSize); status != Status::Ok)
        return status;

    if (const Status status = beginChange(); status != Status::Ok)
        return status;

    Inode file;
    if (const Status status = create(path, false, file); status != Status::Ok)
        return finishChange(status);

    auto created = std::make_unique<NtfsFileWriter>(*this, path, std::move(file)); // finishes the change
    if (const Status status = created->open(expectedSize); status != Status::Ok)
        return status;

    writer = std::move(created);
    return Status::Ok;
}

Status NtfsVolume::createFolder(const std::string& path)
{
    return change([&] {
        Inode folder;
        return create(path, true, folder);
    });
}

Status NtfsVolume::remove(const std::string& path)
{
    return change([&] {
        Inode folder;
        Inode item;
        if (const Status status = openWithFolder(path, folder, item); status != Status::Ok)
            return status;
        if (item->flags & FILE_ATTR_READONLY)
            return Status::AccessDenied;

        errno = 0;
        if (ntfs_check_empty_dir(item.get()) != 0) // files count as empty
            return failure();

        const Name name = storedName(item.get(), folder.get(), path::nameOf(path));
        return unlink(std::move(item), std::move(folder), name);
    });
}

Status NtfsVolume::rename(const std::string& from, const std::string& to)
{
    if (!isLegalName(path::nameOf(to), WINDOWS_NAME_RULES))
        return Status::InvalidName;

    return change([&] {
        Inode source;
        Inode item;
        if (const Status status = openWithFolder(from, source, item); status != Status::Ok)
            return status;

        const Name oldName = storedName(item.get(), source.get(), path::nameOf(from));
        const Name newName = text::toUtf16(path::nameOf(to));
        const uint64_t sourceNumber = source->mft_no;
        const uint64_t itemNumber = item->mft_no;

        item = nullptr; // closed for now, because the new path may lead to the same ones
        source = nullptr;

        if (isSameOrInside(itemNumber, path::parentOf(to)))
            return Status::IntoItself;

        Inode target;
        if (const Status status = openTarget(path::parentOf(to), target); status != Status::Ok)
            return status;
        if (const Status status = open(itemNumber, item); status != Status::Ok)
            return status;

        const bool staysInFolder = target->mft_no == sourceNumber;

        uint64_t existing = 0;
        const Status found = lookUp(target.get(), path::nameOf(to), existing);
        if (found == Status::Ok) {
            // The item itself is only in the way under its other names, such as the short one for old programs.
            const bool isOldName = staysInFolder && MREF(existing) == itemNumber
                                && storedName(item.get(), target.get(), path::nameOf(to)) == oldName;
            if (!isOldName)
                return Status::AlreadyExists;

            if (newName == oldName)
                return Status::Ok;
        } else if (found != Status::NotFound) {
            return found;
        }

        // The item gets its new name before it loses the old one.
        if (const Status status = makeRoomForName(item.get(), newName); status != Status::Ok)
            return status;

        errno = 0;
        if (ntfs_link(item.get(), target.get(), newName.data(), uint8_t(newName.size())) != 0)
            return changeFailure();

        if (staysInFolder)
            return unlink(std::move(item), std::move(target), oldName);

        updateTimes(target.get(), NTFS_UPDATE_MCTIME);
        target = nullptr; // because closing the item opens its other folders

        if (const Status status = open(sourceNumber, source); status != Status::Ok) {
            changeError_ = status; // the item has two names now
            return status;
        }

        return unlink(std::move(item), std::move(source), oldName);
    });
}

Status NtfsVolume::setAttributes(const std::string& path, const Attributes& attributes)
{
    if (path::isRoot(path))
        return Status::AccessDenied;

    return change([&] {
        Inode item;
        if (const Status status = open(path, item); status != Status::Ok)
            return status;

        changeAttributes(item.get(), attributes);
        return Status::Ok;
    });
}

Status NtfsVolume::settle()
{
    const bool isInUse = isWritable() && (volume_->flags & VOLUME_IS_DIRTY);
    return isInUse ? setInUse(false) : Status::Ok;
}

// ---- Finding things ---------------------------------------------------------

Status NtfsVolume::open(uint64_t reference, Inode& inode)
{
    errno = 0;
    inode.reset(ntfs_inode_open(volume_.get(), reference));
    return inode ? Status::Ok : failure();
}

Status NtfsVolume::open(const std::string& path, Inode& inode)
{
    if (const Status status = open(FILE_root, inode); status != Status::Ok)
        return status;

    for (const std::string& name : path::split(path)) {
        uint64_t reference = 0;
        if (const Status status = lookUp(inode.get(), name, reference); status != Status::Ok)
            return status;
        if (const Status status = open(reference, inode); status != Status::Ok)
            return status;
    }

    return Status::Ok;
}

Status NtfsVolume::openWithFolder(const std::string& path, Inode& folder, Inode& item)
{
    if (path::isRoot(path))
        return Status::AccessDenied;
    if (const Status status = open(path::parentOf(path), folder); status != Status::Ok)
        return status;

    uint64_t reference = 0;
    if (const Status status = lookUp(folder.get(), path::nameOf(path), reference); status != Status::Ok)
        return status;

    return open(reference, item);
}

// Opens a folder in which something is to be created.
Status NtfsVolume::openTarget(const std::string& path, Inode& folder)
{
    if (const Status status = open(path, folder); status != Status::Ok)
        return status;
    if (!isFolder(folder.get()))
        return Status::NotFound;
    return isLink(folder.get()) ? Status::WindowsOnly : Status::Ok;
}

// Finds an item in a folder. Upper and lower case only matter if there are several candidates.
Status NtfsVolume::lookUp(ntfs_inode* folder, const std::string& name, uint64_t& reference)
{
    constexpr uint64_t NOT_FOUND = UINT64_MAX;

    if (!isFolder(folder))
        return Status::NotFound;

    const Name units = text::toUtf16(name);
    errno = 0;
    reference = ntfs_inode_lookup_by_name(folder, units.data(), int(units.size()));
    if (reference == NOT_FOUND && errno == ENOENT) {
        const CaseInsensitive caseInsensitive(volume_.get());
        reference = ntfs_inode_lookup_by_name(folder, units.data(), int(units.size()));
    }

    if (reference == NOT_FOUND)
        return errno == ENOENT ? Status::NotFound : failure();

    return MREF(reference) < FILE_first_user ? Status::AccessDenied : Status::Ok; // files of the file system itself
}

// Whether a path leads to the given folder or to something below it. Compares the numbers of
// their records, because the same folder can be spelled in several ways.
bool NtfsVolume::isSameOrInside(uint64_t folderNumber, std::string path)
{
    for (; !path::isRoot(path); path = path::parentOf(path)) {
        Inode inode;
        if (open(path, inode) == Status::Ok && inode->mft_no == folderNumber)
            return true;
    }

    return false;
}

// ---- Changing things --------------------------------------------------------

Status NtfsVolume::beginChange()
{
    if (!isWritable())
        return checkWritable();
    if (const Status status = findSpace(0); status != Status::Ok) // even removing something can take a cluster
        return status;

    const bool isInUse = volume_->flags & VOLUME_IS_DIRTY;
    if (!isInUse) {
        if (const Status status = setInUse(true); status != Status::Ok)
            return status;
    }

    freeSpaceBefore_ = freeSpace_;
    changeError_ = Status::Ok;
    (void)device_.takeError(); // of something that was only read
    return Status::Ok;
}

// Sends the change to the disk, or takes it back if a part of it has failed. All files
// and folders must have been closed. `status` is what the change has led to otherwise.
Status NtfsVolume::finishChange(Status status)
{
    if (!isWritable())
        return checkWritable();

    if (changeError_ == Status::Ok) {
        ntfs_inode* const fileTable = volume_->mft_ni; // stays open, but may have grown
        errno = 0;
        const bool isSaved = !NInoDirty(fileTable) || ntfs_inode_sync(fileTable) == 0;
        changeError_ = isSaved ? device_.takeError() : failure(); // the library carries on after some errors
    }

    if (changeError_ != Status::Ok)
        return takeBackChange();

    return firstError(device_.cache().flush(), status);
}

Status NtfsVolume::takeBackChange()
{
    freeSpace_ = freeSpaceBefore_;

    // The library has parts of the change in its own memory, so it has to load the volume again.
    const bool isTakenBack = device_.cache().takeBack() && load() == Status::Ok && !NVolReadOnly(volume_);
    return isTakenBack ? changeError_ : giveUp(changeError_);
}

// For a change that is on the disk in part and cannot be finished. The volume stays marked.
Status NtfsVolume::giveUp(Status reason)
{
    device_.cache().refuseWrites(reason);
    return reason;
}

// Sets or removes the mark that makes Windows check the volume.
Status NtfsVolume::setInUse(bool isInUse)
{
    if (const Status status = device_.cache().flush(); status != Status::Ok) // the mark goes last
        return status;

    const le16 flags = isInUse ? volume_->flags | VOLUME_IS_DIRTY : volume_->flags & ~VOLUME_IS_DIRTY;
    errno = 0;
    if (ntfs_volume_write_flags(volume_.get(), flags) != 0)
        return giveUp(failure());

    return device_.cache().flush();
}

// Leaves `item` open.
Status NtfsVolume::create(const std::string& path, bool isFolder, Inode& item)
{
    const std::string name = path::nameOf(path);
    if (!isLegalName(name, WINDOWS_NAME_RULES))
        return Status::InvalidName;

    Inode folder;
    if (const Status status = openTarget(path::parentOf(path), folder); status != Status::Ok)
        return status;

    uint64_t existing = 0;
    if (const Status found = lookUp(folder.get(), name, existing); found != Status::NotFound)
        return found == Status::Ok ? Status::AlreadyExists : found;

    constexpr le32 OWN_ACCESS_RIGHTS = 0; // instead of an entry in the volume's list of them
    const Name units = text::toUtf16(name);
    errno = 0;
    item.reset(ntfs_create(folder.get(), OWN_ACCESS_RIGHTS, units.data(), uint8_t(units.size()),
                           isFolder ? S_IFDIR : S_IFREG));
    if (!item)
        return changeFailure();

    updateTimes(folder.get(), NTFS_UPDATE_MCTIME);
    return Status::Ok; // `folder` is closed before `item`, which opens it again when it is closed
}

// Prepares the record of a file for a second name. If there is no room for it, the library spreads the record over
// several places of the disk. A drive that is pulled out before all of them are written has lost the file. So contents
// that are in the record too get clusters of their own instead, the largest first. That is of no use for very long
// names, nor for folders with a few items.
Status NtfsVolume::makeRoomForName(ntfs_inode* item, const Name& name)
{
    constexpr uint32_t REFERENCE_BYTES = offsetof(ATTR_RECORD, non_resident_end) + 8; // to contents that are elsewhere
    constexpr uint32_t ALIGNMENT = 8; // of everything in a record

    const uint32_t nameBytes = uint32_t(sizeof(FILE_NAME_ATTR) + name.size() * sizeof(ntfschar));
    const uint32_t neededBytes = offsetof(ATTR_RECORD, resident_end) + uint32_t(roundUp(nameBytes, ALIGNMENT));
    uint32_t freeBytes = item->mrec->bytes_allocated - item->mrec->bytes_in_use;
    if (neededBytes <= freeBytes)
        return Status::Ok;

    // Apart from what is usually meant by the contents of a file, there can be others that have names.
    struct Contents {
        Name name;
        uint32_t savedBytes;
    };

    std::vector<Contents> movable;
    uint32_t savedBytes = 0;
    {
        const Search search(ntfs_attr_get_search_ctx(item, nullptr));
        while (search && ntfs_attr_lookup(AT_DATA, nullptr, 0, CASE_SENSITIVE, 0, nullptr, 0, search.get()) == 0) {
            const ATTR_RECORD& attribute = *search->attr;
            const uint32_t newBytes = REFERENCE_BYTES
                                    + uint32_t(roundUp(attribute.name_length * sizeof(ntfschar), ALIGNMENT));
            if (attribute.non_resident || search->ntfs_ino != item || attribute.length <= newBytes)
                continue;

            const auto* const start = reinterpret_cast<const uint8_t*>(&attribute) + attribute.name_offset;
            const auto* const characters = reinterpret_cast<const ntfschar*>(start);
            movable.push_back({Name(characters, characters + attribute.name_length), attribute.length - newBytes});
            savedBytes += movable.back().savedBytes;
        }
    }

    if (neededBytes > freeBytes + savedBytes)
        return Status::Ok;

    std::sort(movable.begin(), movable.end(),
              [](const Contents& a, const Contents& b) { return a.savedBytes > b.savedBytes; });

    for (Contents& contents : movable) {
        if (neededBytes <= freeBytes)
            break;

        const bool isUnnamed = contents.name.empty();
        errno = 0;
        const Attribute data(ntfs_attr_open(item, AT_DATA, isUnnamed ? AT_UNNAMED : contents.name.data(),
                                            uint32_t(contents.name.size())));
        if (!data || ntfs_attr_force_non_resident(data.get()) != 0)
            return changeFailure();

        if (isUnnamed)
            item->allocated_size = data->allocated_size; // The folder has a copy of this.

        freeBytes += contents.savedBytes;
    }

    return Status::Ok;
}

// Takes a name away from an item, which is deleted if that was the last one.
Status NtfsVolume::unlink(Inode item, Inode folder, const Name& name)
{
    errno = 0;
    // Closes both, whatever happens.
    const int result = ntfs_delete(volume_.get(), nullptr, item.release(), folder.release(), name.data(),
                                   uint8_t(name.size()));
    return result == 0 ? Status::Ok : changeFailure();
}

// ---- Free space -------------------------------------------------------------

uint64_t NtfsVolume::FreeSpace::countedClusters() const
{
    return std::accumulate(clusters.begin(), clusters.end(), uint64_t(0));
}

// Reads a part of the bitmap in which used clusters are ones. The library puts files behind
// the area for the file table as long as there is space, so the first part is the one there.
Status NtfsVolume::countNextPart()
{
    constexpr uint32_t PART_BYTES = NTFS_PART_CLUSTERS / 8;
    const size_t firstPart = size_t(volume_->mft_zone_end / NTFS_PART_CLUSTERS);
    const size_t part = (firstPart + freeSpace_.countedParts) % freeSpace_.clusters.size();

    std::vector<uint32_t> bitmap(PART_BYTES / sizeof(uint32_t), UINT32_MAX);
    errno = 0;
    if (ntfs_attr_pread(volume_->lcnbmp_na, s64(part) * PART_BYTES, PART_BYTES, bitmap.data()) < 0)
        return failure();

    uint32_t freeClusters = 0;
    for (const uint32_t bits : bitmap)
        freeClusters += uint32_t(__builtin_popcount(~bits));

    freeSpace_.clusters[part] = freeClusters;
    ++freeSpace_.countedParts;
    return Status::Ok;
}

// Whether there is room for so many bytes. The library only uses space that has been counted,
// so this counts until there is also enough for whatever else is needed, or nothing left to count.
Status NtfsVolume::findSpace(uint64_t bytes)
{
    const auto countedBytes = [this] { return freeSpace_.countedClusters() * volume_->cluster_size; };
    while (countedBytes() < largestNeedFor(bytes) && !freeSpace_.isComplete()) {
        if (const Status status = countNextPart(); status != Status::Ok)
            return status;
    }

    return countedBytes() < spaceNeededFor(bytes) ? Status::DiskFull : Status::Ok;
}

// A small change is simply tried, and taken back if there is not enough space for the tables after all.
// A large file in many pieces may change more of them than the cache can hold until the end, and what
// has been sent cannot be taken back. Such a file is only begun if there is enough space in any case.
uint64_t NtfsVolume::spaceNeededFor(uint64_t fileSize) const
{
    constexpr uint64_t CLUSTERS_PER_BLOCK = 8 * BlockCache::BLOCK_BYTES; // of the bitmap
    const uint64_t clusters = fileSize / volume_->cluster_size;
    const uint64_t blocksOfBitmap = std::min<uint64_t>(clusters, volume_->nr_clusters / CLUSTERS_PER_BLOCK);
    const uint64_t blocksOfList = clusters * BYTES_PER_PIECE / BlockCache::BLOCK_BYTES;

    const bool fitsIntoCache = blocksOfBitmap + blocksOfList < NtfsDevice::CACHE_BLOCKS / 2;
    return fitsIntoCache ? fileSize : largestNeedFor(fileSize);
}

// The space for a file of which every cluster is a piece of its own, and for the records and folders.
uint64_t NtfsVolume::largestNeedFor(uint64_t fileSize) const
{
    const uint64_t forListOfPieces = fileSize / volume_->cluster_size * BYTES_PER_PIECE;
    const uint64_t forRecordsAndFolders = std::max<uint64_t>(64 * 1024, 8 * uint64_t(volume_->cluster_size));
    return fileSize + forListOfPieces + forRecordsAndFolders;
}

// ---- Failures ---------------------------------------------------------------

Status NtfsVolume::failure()
{
    return explainFailure(device_);
}

Status NtfsVolume::changeFailure()
{
    changeError_ = failure();
    return changeError_;
}
