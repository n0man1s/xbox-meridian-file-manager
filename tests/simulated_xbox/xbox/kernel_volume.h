// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/drive.h"

#include <functional>

// Stands in for the drives of the Xbox itself. There are none here, except for those that a test makes up.
class KernelVolume : public Volume {
public:
    void markAsRemoved() {}
};

inline std::function<std::shared_ptr<Volume>(const std::string& device)> openKernelVolume;

inline Status openKernelDrive(const std::string& device, const std::string& name, const char* description, Drive& drive)
{
    drive.volume = openKernelVolume ? openKernelVolume(device) : nullptr;
    if (!drive.volume)
        return Status::NotFound;

    drive.name = name;
    drive.description = description;
    drive.kernelDevice = device;
    drive.refreshSpace();
    return Status::Ok;
}
