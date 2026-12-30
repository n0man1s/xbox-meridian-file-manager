// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Access to nxdk's USB stack, which is not thread-safe: hold a UsbLock around
// every call into it. The lock may be taken again by the thread that holds it.
class UsbLock {
public:
    UsbLock();
    ~UsbLock();
    UsbLock(const UsbLock&) = delete;
    UsbLock& operator=(const UsbLock&) = delete;
};

// Starts a background thread that wakes up the USB controller, which takes a moment, and
// from then on notices devices as they come and go and keeps the gamepads reporting. Call once.
void startUsbHost();
