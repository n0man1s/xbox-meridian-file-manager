// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/status.h"

const char* describe(Status status)
{
    switch (status) {
    case Status::Ok:                return "Done";
    case Status::NotFound:          return "File or folder not found";
    case Status::AlreadyExists:     return "Name already exists";
    case Status::FileChanged:       return "File or drive has changed";
    case Status::AccessDenied:      return "Item is in use or protected";
    case Status::ReadOnly:          return "Drive is read-only";
    case Status::NotEjected:        return "Not ejected safely: check and eject it in Windows";
    case Status::DiskFull:          return "Not enough space";
    case Status::DirectoryFull:     return "Folder is full";
    case Status::DirectoryNotEmpty: return "Folder is not empty";
    case Status::InvalidName:       return "Name not allowed on this drive";
    case Status::FileTooLarge:      return "File is too large for this drive";
    case Status::SameFolder:        return "Both panels show the same folder";
    case Status::IntoItself:        return "Cannot place a folder inside itself";
    case Status::DeviceRemoved:     return "Drive was removed";
    case Status::NotReady:          return "Drive is not ready yet";
    case Status::IoError:
    case Status::LostWrite:         return "Drive read or write error";
    case Status::Corrupt:           return "File system is damaged";
    case Status::Unreliable:        return "Written data was lost: defective or fake drive";
    case Status::Unsupported:       return "Not supported on this drive";
    case Status::WindowsOnly:       return "Only Windows can open this item";
    case Status::OutOfMemory:       return "Not enough memory";
    case Status::Canceled:          return "Canceled";
    }

    return "Unknown error";
}
