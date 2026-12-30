// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

// Outcome of every storage call in the app. nxdk builds without C++ exceptions,
// so failures travel as return values and must never be ignored.
enum class [[nodiscard]] Status : uint8_t {
    Ok,
    NotFound,
    AlreadyExists,
    FileChanged, // it is not the same anymore as when it was read
    AccessDenied,
    ReadOnly,
    NotEjected,
    DiskFull,
    DirectoryFull,
    DirectoryNotEmpty,
    InvalidName,
    FileTooLarge,
    SameFolder,
    IntoItself,
    DeviceRemoved,
    NotReady,
    IoError,
    LostWrite, // an earlier write, which was held back, has failed only now
    Corrupt,
    Unreliable, // what was read back is not what was written
    Unsupported,
    WindowsOnly,
    OutOfMemory,
    Canceled,
};

// Joins the outcomes of two steps that both have to be done.
constexpr Status firstError(Status first, Status second)
{
    return first != Status::Ok ? first : second;
}

// Short text in plain English for dialogs, without a period at the end.
const char* describe(Status status);
