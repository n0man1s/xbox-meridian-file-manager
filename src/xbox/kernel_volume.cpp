// SPDX-License-Identifier: GPL-3.0-or-later
#include "xbox/kernel_volume.h"

#include "core/arithmetic.h"
#include "core/critical_items.h"
#include "core/path.h"
#include "core/text.h"

#include <xboxkrnl/xboxkrnl.h>

#include <algorithm>

namespace {

constexpr char SYSTEM_PARTITION[] = "\\Device\\Harddisk0\\Partition2"; // C:

// Status codes that nxdk's headers leave out.
constexpr ULONG NT_NO_SUCH_FILE = 0xC000000F;
constexpr ULONG NT_NO_SUCH_DEVICE = 0xC000000E;
constexpr ULONG NT_DISK_FULL = 0xC000007F;
constexpr ULONG NT_MEDIA_WRITE_PROTECTED = 0xC00000A2;
constexpr ULONG NT_DEVICE_NOT_READY = 0xC00000A3;
constexpr ULONG NT_DIRECTORY_NOT_EMPTY = 0xC0000101;
constexpr ULONG NT_FILE_CORRUPT = 0xC0000102;
constexpr ULONG NT_CANNOT_DELETE = 0xC0000121;
constexpr ULONG NT_UNRECOGNIZED_VOLUME = 0xC000014F;
constexpr ULONG NT_CANNOT_MAKE = 0xC00002EA;

Status toStatus(NTSTATUS result)
{
    if (NT_SUCCESS(result))
        return Status::Ok;

    switch (ULONG(result)) {
    case STATUS_OBJECT_NAME_NOT_FOUND:
    case STATUS_OBJECT_PATH_NOT_FOUND:
    case NT_NO_SUCH_FILE:               return Status::NotFound;
    case STATUS_OBJECT_NAME_COLLISION:  return Status::AlreadyExists;
    case STATUS_ACCESS_DENIED:
    case STATUS_SHARING_VIOLATION:
    case STATUS_FILE_IS_A_DIRECTORY:
    case NT_CANNOT_DELETE:              return Status::AccessDenied;
    case STATUS_OBJECT_NAME_INVALID:    return Status::InvalidName;
    case NT_MEDIA_WRITE_PROTECTED:      return Status::ReadOnly;
    case NT_DISK_FULL:                  return Status::DiskFull;
    case NT_CANNOT_MAKE:                return Status::DirectoryFull;
    case NT_DIRECTORY_NOT_EMPTY:        return Status::DirectoryNotEmpty;
    case NT_FILE_CORRUPT:               return Status::Corrupt;
    case NT_UNRECOGNIZED_VOLUME:        return Status::Unsupported;
    case NT_NO_SUCH_DEVICE:
    case NT_DEVICE_NOT_READY:           return Status::DeviceRemoved;
    case STATUS_INSUFFICIENT_RESOURCES:
    case STATUS_NO_MEMORY:              return Status::OutOfMemory;
    default:                            return Status::IoError;
    }
}

ULONG toFileAttributes(const Attributes& attributes)
{
    const ULONG bits = attributes.toBits();
    return bits ? bits : FILE_ATTRIBUTE_NORMAL; // zero would mean "leave unchanged"
}

Entry describeEntry(std::string name, ULONG attributes, const LARGE_INTEGER& size, const LARGE_INTEGER& modified,
                    bool isOnDisc)
{
    Entry entry;
    entry.name = std::move(name);
    entry.isFolder = attributes & FILE_ATTRIBUTE_DIRECTORY;
    entry.size = entry.isFolder ? 0 : uint64_t(size.QuadPart);
    entry.modified = fromFileTime(uint64_t(modified.QuadPart)); // unknown on game discs, which do not store times
    entry.attributes = Attributes::fromBits(attributes);
    if (isOnDisc)
        entry.attributes.readOnly = false; // everything there claims to be, which copies should not inherit

    return entry;
}

// For the kernel, a path ends at the first zero, and has '\\' for a separator. See path::isUsableName().
bool canKernelFind(const std::string& name)
{
    return path::isUsableName(name) && name.find('\0') == std::string::npos && name.find('\\') == std::string::npos;
}

// A path in the two forms that kernel calls expect.
class KernelName {
public:
    explicit KernelName(std::string path) : path_(std::move(path))
    {
        RtlInitAnsiString(&string_, path_.c_str());
        InitializeObjectAttributes(&attributes_, &string_, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    }

    KernelName(const KernelName&) = delete;
    KernelName& operator=(const KernelName&) = delete;

    const ANSI_STRING& string() const { return string_; }
    OBJECT_ATTRIBUTES* attributes() { return &attributes_; }

private:
    std::string path_;
    ANSI_STRING string_;
    OBJECT_ATTRIBUTES attributes_;
};

// An open kernel file or folder that closes itself.
class KernelFile {
public:
    KernelFile() = default;
    ~KernelFile() { (void)close(); }
    KernelFile(const KernelFile&) = delete;
    KernelFile& operator=(const KernelFile&) = delete;

    Status open(const std::string& path, ACCESS_MASK access, ULONG options)
    {
        KernelName name(path);
        IO_STATUS_BLOCK io;
        return keepHandle(NtOpenFile(&handle_, access | SYNCHRONIZE, name.attributes(), &io, FILE_SHARE_READ,
                                     options | FILE_SYNCHRONOUS_IO_NONALERT));
    }

    // Fails when the file or folder exists already.
    Status create(const std::string& path, ACCESS_MASK access, ULONG options, uint64_t allocationSize)
    {
        KernelName name(path);
        IO_STATUS_BLOCK io;
        LARGE_INTEGER allocation;
        allocation.QuadPart = LONGLONG(allocationSize);
        return keepHandle(NtCreateFile(&handle_, access | SYNCHRONIZE, name.attributes(), &io, &allocation,
                                       FILE_ATTRIBUTE_NORMAL, 0, FILE_CREATE, options | FILE_SYNCHRONOUS_IO_NONALERT));
    }

    template <typename Information>
    Status queryInformation(Information& information, FILE_INFORMATION_CLASS type)
    {
        IO_STATUS_BLOCK io;
        information = {};
        return toStatus(NtQueryInformationFile(handle_, &io, &information, sizeof information, type));
    }

    template <typename Information>
    Status setInformation(Information information, FILE_INFORMATION_CLASS type)
    {
        IO_STATUS_BLOCK io;
        return toStatus(NtSetInformationFile(handle_, &io, &information, sizeof information, type));
    }

    // The kernel deletes the file or folder as soon as it is closed.
    Status markForDeletion()
    {
        FILE_DISPOSITION_INFORMATION disposition;
        disposition.DeleteFile = TRUE;
        return setInformation(disposition, FileDispositionInformation);
    }

    Status close()
    {
        if (handle_ == INVALID_HANDLE)
            return Status::Ok;

        const NTSTATUS result = NtClose(handle_);
        handle_ = INVALID_HANDLE;
        return toStatus(result);
    }

    HANDLE handle() const { return handle_; }

private:
    static constexpr HANDLE INVALID_HANDLE = nullptr;

    // The kernel leaves the handle undefined when it fails.
    Status keepHandle(NTSTATUS result)
    {
        if (!NT_SUCCESS(result))
            handle_ = INVALID_HANDLE;

        return toStatus(result);
    }

    HANDLE handle_ = INVALID_HANDLE;
};

class KernelFileReader final : public FileReader {
public:
    Status open(const std::string& path)
    {
        if (const Status status = file_.open(path, FILE_READ_DATA, FILE_NON_DIRECTORY_FILE | FILE_SEQUENTIAL_ONLY);
            status != Status::Ok)
            return status;

        FILE_NETWORK_OPEN_INFORMATION information;
        const Status status = file_.queryInformation(information, FileNetworkOpenInformation);
        size_ = uint64_t(information.EndOfFile.QuadPart);
        return status;
    }

    uint64_t size() const override { return size_; }

    Status read(void* buffer, uint32_t capacity, uint32_t& bytesRead) override
    {
        IO_STATUS_BLOCK io;
        const NTSTATUS result = NtReadFile(file_.handle(), nullptr, nullptr, nullptr, &io, buffer, capacity, nullptr);
        const bool isAtEnd = ULONG(result) == STATUS_END_OF_FILE;
        bytesRead = NT_SUCCESS(result) ? uint32_t(io.Information) : 0;
        return isAtEnd ? Status::Ok : toStatus(result);
    }

    Status skip(uint64_t count) override
    {
        FILE_POSITION_INFORMATION position;
        if (const Status status = file_.queryInformation(position, FilePositionInformation); status != Status::Ok)
            return status;

        position.CurrentByteOffset.QuadPart += LONGLONG(count);
        return file_.setInformation(position, FilePositionInformation);
    }

private:
    KernelFile file_;
    uint64_t size_ = 0;
};

// FATX cannot store years before 2000, and the kernel does not check that: 1970 would become 2098.
DateTime limitToFatx(const DateTime& time)
{
    return time.isKnown() ? unpackDateTime(packDateTime(time, FATX_FIRST_YEAR), FATX_FIRST_YEAR) : time;
}

class KernelFileWriter final : public FileWriter {
public:
    ~KernelFileWriter() override
    {
        if (!isCommitted_)
            (void)file_.markForDeletion();
    }

    Status open(const std::string& path, uint64_t expectedSize)
    {
        const Status status = file_.create(path, FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES | DELETE,
                                           FILE_NON_DIRECTORY_FILE | FILE_SEQUENTIAL_ONLY, expectedSize);
        isCommitted_ = status != Status::Ok; // nothing to clean up when there is no file
        return status;
    }

    Status write(const void* data, uint32_t size) override
    {
        IO_STATUS_BLOCK io;
        return toStatus(
            NtWriteFile(file_.handle(), nullptr, nullptr, nullptr, &io, const_cast<void*>(data), size, nullptr));
    }

    Status commit(const DateTime& modified, const Attributes& attributes) override
    {
        IO_STATUS_BLOCK io;
        if (const Status status = toStatus(NtFlushBuffersFile(file_.handle(), &io)); status != Status::Ok)
            return status;

        FILE_BASIC_INFORMATION basic = {};
        basic.LastWriteTime.QuadPart = LONGLONG(toFileTime(limitToFatx(modified))); // unknown is 0: "leave unchanged"
        basic.FileAttributes = toFileAttributes(attributes);
        if (const Status status = file_.setInformation(basic, FileBasicInformation); status != Status::Ok)
            return status;

        isCommitted_ = true;
        return file_.close();
    }

private:
    KernelFile file_;
    bool isCommitted_ = false;
};

} // namespace

Status KernelVolume::mount(const std::string& device, std::unique_ptr<Volume>& volume)
{
    const bool isDisc = device.find("CdRom") != std::string::npos;
    std::unique_ptr<KernelVolume> candidate(new KernelVolume(device, isDisc));
    SpaceInfo space;
    if (const Status status = candidate->querySpace(space); status != Status::Ok)
        return status;

    candidate->isSystemDrive_ = device == SYSTEM_PARTITION || (!isDisc && isSystemDrive(*candidate));
    volume = std::move(candidate);
    return Status::Ok;
}

const char* KernelVolume::criticalReason(const std::string& path)
{
    return isDisc_ ? nullptr : findCriticalReason(*this, isSystemDrive_, path);
}

Status KernelVolume::querySpace(SpaceInfo& space)
{
    if (isRemoved_)
        return Status::DeviceRemoved;

    KernelFile root;
    if (const Status status = root.open(kernelPath(path::ROOT), FILE_LIST_DIRECTORY, FILE_DIRECTORY_FILE);
        status != Status::Ok)
        return status;

    FILE_FS_SIZE_INFORMATION size;
    IO_STATUS_BLOCK io;
    const NTSTATUS result = NtQueryVolumeInformationFile(root.handle(), &io, &size, sizeof size, FileFsSizeInformation);
    if (!NT_SUCCESS(result))
        return toStatus(result);

    bytesPerCluster_ = uint32_t(size.SectorsPerAllocationUnit * size.BytesPerSector);
    space.totalBytes = uint64_t(size.TotalAllocationUnits.QuadPart) * bytesPerCluster_;
    space.freeBytes = uint64_t(size.AvailableAllocationUnits.QuadPart) * bytesPerCluster_;
    return Status::Ok;
}

Status KernelVolume::list(const std::string& folder, std::vector<Entry>& entries)
{
    entries.clear();

    if (isRemoved_)
        return Status::DeviceRemoved;

    KernelFile directory;
    if (const Status status = directory.open(kernelPath(folder), FILE_LIST_DIRECTORY, FILE_DIRECTORY_FILE);
        status != Status::Ok)
        return status;

    alignas(FILE_DIRECTORY_INFORMATION) uint8_t buffer[4096];
    for (BOOLEAN isFirst = TRUE;; isFirst = FALSE) {
        IO_STATUS_BLOCK io;
        const NTSTATUS result = NtQueryDirectoryFile(directory.handle(), nullptr, nullptr, nullptr, &io, buffer,
                                                     sizeof buffer, FileDirectoryInformation, nullptr, isFirst);
        // An empty folder is "no such file" on the first call and "no more files" later on.
        if (ULONG(result) == STATUS_NO_MORE_FILES || ULONG(result) == NT_NO_SUCH_FILE)
            return Status::Ok;
        if (!NT_SUCCESS(result))
            return toStatus(result);

        for (const uint8_t* position = buffer;;) {
            const auto* raw = reinterpret_cast<const FILE_DIRECTORY_INFORMATION*>(position);
            Entry entry = describeEntry(text::fromWindows1252(raw->FileName, raw->FileNameLength), raw->FileAttributes,
                                        raw->EndOfFile, raw->LastWriteTime, isDisc_);
            if (canKernelFind(entry.name) && entry.name != "." && entry.name != "..")
                entries.push_back(std::move(entry));

            if (raw->NextEntryOffset == 0)
                break;

            position += raw->NextEntryOffset;
        }
    }
}

Status KernelVolume::stat(const std::string& path, Entry& entry)
{
    entry = {};

    if (isRemoved_)
        return Status::DeviceRemoved;

    if (path::isRoot(path)) {
        entry.isFolder = true;
        return Status::Ok;
    }

    KernelName name(kernelPath(path));
    FILE_NETWORK_OPEN_INFORMATION information;
    if (const NTSTATUS result = NtQueryFullAttributesFile(name.attributes(), &information); !NT_SUCCESS(result))
        return toStatus(result);

    entry = describeEntry(path::nameOf(path), information.FileAttributes, information.EndOfFile,
                          information.LastWriteTime, isDisc_);
    entry.allocatedBytes = roundUp(entry.size, bytesPerCluster_);
    return Status::Ok;
}

Status KernelVolume::openFile(const std::string& path, std::unique_ptr<FileReader>& reader)
{
    if (isRemoved_)
        return Status::DeviceRemoved;

    auto file = std::make_unique<KernelFileReader>();
    if (const Status status = file->open(kernelPath(path)); status != Status::Ok)
        return status;

    reader = std::move(file);
    return Status::Ok;
}

Status KernelVolume::createFile(const std::string& path, uint64_t expectedSize, std::unique_ptr<FileWriter>& writer)
{
    if (!isWritable())
        return Status::ReadOnly;
    if (!isLegalName(path::nameOf(path), FATX_NAME_RULES))
        return Status::InvalidName;
    if (expectedSize > maxFileSize())
        return Status::FileTooLarge;

    auto file = std::make_unique<KernelFileWriter>();
    if (const Status status = file->open(kernelPath(path), expectedSize); status != Status::Ok)
        return status;

    writer = std::move(file);
    return Status::Ok;
}

Status KernelVolume::createFolder(const std::string& path)
{
    if (!isWritable())
        return Status::ReadOnly;
    if (!isLegalName(path::nameOf(path), FATX_NAME_RULES))
        return Status::InvalidName;

    KernelFile folder;
    return folder.create(kernelPath(path), FILE_LIST_DIRECTORY, FILE_DIRECTORY_FILE, 0);
}

Status KernelVolume::remove(const std::string& path)
{
    if (!isWritable())
        return Status::ReadOnly;

    KernelFile file;
    if (const Status status = file.open(kernelPath(path), DELETE, 0); status != Status::Ok)
        return status;
    if (const Status status = file.markForDeletion(); status != Status::Ok)
        return status;

    return file.close(); // this is what deletes it
}

Status KernelVolume::rename(const std::string& from, const std::string& to)
{
    if (!isWritable())
        return Status::ReadOnly;
    if (!isLegalName(path::nameOf(to), FATX_NAME_RULES))
        return Status::InvalidName;
    if (path::isInside(to, from))
        return Status::IntoItself;

    const auto renameTo = [this, &from](const std::string& target) {
        KernelFile file;
        if (const Status status = file.open(kernelPath(from), DELETE, 0); status != Status::Ok)
            return status;

        const KernelName name(kernelPath(target));
        FILE_RENAME_INFORMATION information;
        information.ReplaceIfExists = FALSE;
        information.RootDirectory = nullptr;
        information.FileName = name.string();
        return file.setInformation(information, FileRenameInformation);
    };

    const Status status = renameTo(to);
    const bool changesOnlyCase = from != to && path::isSame(from, to);
    if (status != Status::AlreadyExists || !changesOnlyCase)
        return status;

    // The kernel mistakes the old name for a conflict. Going through a third name avoids that.
    std::string temporary;
    if (const Status found = findUnusedPath(from, temporary); found != Status::Ok)
        return found;
    if (const Status toTemporary = renameTo(temporary); toTemporary != Status::Ok)
        return toTemporary;

    const Status renamed = rename(temporary, to);
    if (renamed != Status::Ok)
        (void)rename(temporary, from); // something else has the new name after all

    return renamed;
}

Status KernelVolume::setAttributes(const std::string& path, const Attributes& attributes)
{
    if (!isWritable())
        return Status::ReadOnly;

    KernelFile file;
    if (const Status status = file.open(kernelPath(path), FILE_WRITE_ATTRIBUTES, 0); status != Status::Ok)
        return status;

    FILE_BASIC_INFORMATION basic = {};
    basic.FileAttributes = toFileAttributes(attributes);
    return file.setInformation(basic, FileBasicInformation);
}

std::string toKernelPath(const std::string& device, const std::string& path)
{
    std::string result = device + text::toWindows1252(path);
    std::replace(result.begin(), result.end(), '/', '\\');
    return result;
}

Status openKernelDrive(const std::string& device, const std::string& name, const char* description, Drive& drive)
{
    std::unique_ptr<Volume> volume;
    if (const Status status = KernelVolume::mount(device, volume); status != Status::Ok)
        return status;

    drive.name = name;
    drive.description = description;
    drive.format = volume->fileSystemName();
    drive.volume = std::move(volume);
    drive.kernelDevice = device;
    drive.refreshSpace();
    return Status::Ok;
}
