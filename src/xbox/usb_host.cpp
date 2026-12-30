// SPDX-License-Identifier: GPL-3.0-or-later
#include "xbox/usb_host.h"

#include "xbox/gamepad.h"
#include "xbox/usb_transport.h"

#include <usbh_lib.h>
#include <windows.h>
#include <xboxkrnl/xboxkrnl.h>

namespace {

constexpr DWORD POLL_INTERVAL_MS = 8; // the rate at which Xbox gamepads refresh

RTL_CRITICAL_SECTION usbSection;

DWORD WINAPI runUsb(void*)
{
    {
        UsbLock lock;
        usbh_core_init(); // clears the list of drivers, so they have to be registered after it
        registerGamepadDriver();
        UsbTransport::registerDriver();
    }

    for (;;) {
        {
            UsbLock lock;
            usbh_pooling_hubs();
            requestGamepadReports();
        }

        Sleep(POLL_INTERVAL_MS);
    }
}

} // namespace

UsbLock::UsbLock()
{
    RtlEnterCriticalSection(&usbSection);
}

UsbLock::~UsbLock()
{
    RtlLeaveCriticalSection(&usbSection);
}

void startUsbHost()
{
    RtlInitializeCriticalSection(&usbSection);
    CloseHandle(CreateThread(nullptr, 0, runUsb, nullptr, 0, nullptr));
}
