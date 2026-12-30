// SPDX-License-Identifier: GPL-3.0-or-later
#include "xbox/xbox_platform.h"

#include "xbox/gamepad.h"
#include "xbox/kernel_volume.h"
#include "xbox/usb_host.h"

#include <hal/xbox.h>
#include <windows.h>

XboxPlatform::XboxPlatform()
{
    startUsbHost();
    storageWorker_.start();
}

uint32_t XboxPlatform::milliseconds()
{
    return GetTickCount();
}

ButtonSet XboxPlatform::heldButtons()
{
    return readGamepadButtons();
}

void XboxPlatform::launch(const Drive& drive, const std::string& path)
{
    XLaunchXBE(toKernelPath(drive.kernelDevice, path).c_str());
}

void XboxPlatform::returnToDashboard()
{
    XLaunchXBE(nullptr);
}
