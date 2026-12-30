// SPDX-License-Identifier: GPL-3.0-or-later
#include "xbox/gamepad.h"

#include <usbh_lib.h>
#include <xid_driver.h>
#include <xboxkrnl/xboxkrnl.h>

#include <cstring>

namespace {

constexpr uint8_t PRESS_THRESHOLD = 48;    // of 255, for the pressure-sensitive buttons
constexpr int16_t STICK_THRESHOLD = 18000; // of 32767, for using the stick like a D-pad

// Digital buttons in xid_gamepad_in::dButtons.
constexpr uint16_t DPAD_UP = 0x0001;
constexpr uint16_t DPAD_DOWN = 0x0002;
constexpr uint16_t DPAD_LEFT = 0x0004;
constexpr uint16_t DPAD_RIGHT = 0x0008;
constexpr uint16_t START = 0x0010;
constexpr uint16_t BACK = 0x0020;
constexpr uint16_t LEFT_STICK = 0x0040;

struct Pad {
    xid_dev_t* device = nullptr; // guarded by UsbLock
    xid_gamepad_in report = {};  // written by the USB interrupt
};

Pad pads[CONFIG_XID_MAX_DEV];

// Runs in the USB interrupt's deferred routine, where the USB stack must not be called. So this does not ask for the
// next report. The USB thread does that.
void onReport(UTR_T* transfer)
{
    if (transfer->status < 0 || transfer->xfer_len < sizeof(xid_gamepad_in))
        return;

    for (Pad& pad : pads) {
        if (pad.device == transfer->context)
            std::memcpy(&pad.report, transfer->buff, sizeof pad.report);
    }
}

void onConnect(xid_dev_t* device, int)
{
    if (device->xid_desc.bType != XID_TYPE_GAMECONTROLLER)
        return;

    for (Pad& pad : pads) {
        if (!pad.device) {
            pad.report = {};
            pad.device = device;
            return;
        }
    }
}

void onDisconnect(xid_dev_t* device, int)
{
    for (Pad& pad : pads) {
        if (pad.device == device) {
            pad.device = nullptr;
            pad.report = {}; // releases everything that was held down
        }
    }
}

ButtonSet toButtons(const xid_gamepad_in& report)
{
    ButtonSet buttons;
    const auto add = [&buttons](Button button, bool isDown) {
        if (isDown)
            buttons.add(button);
    };

    const auto addStick = [&add](int x, int y) {
        add(Button::Up, y > STICK_THRESHOLD);
        add(Button::Down, y < -STICK_THRESHOLD);
        add(Button::Left, x < -STICK_THRESHOLD);
        add(Button::Right, x > STICK_THRESHOLD);
    };

    // Pressing the stick down tilts it easily, which is not meant to move anything.
    const bool isStickPressed = report.dButtons & LEFT_STICK;
    add(Button::LeftStick, isStickPressed);
    if (!isStickPressed)
        addStick(report.leftStickX, report.leftStickY);

    addStick(report.rightStickX, report.rightStickY);

    add(Button::Up, report.dButtons & DPAD_UP);
    add(Button::Down, report.dButtons & DPAD_DOWN);
    add(Button::Left, report.dButtons & DPAD_LEFT);
    add(Button::Right, report.dButtons & DPAD_RIGHT);
    add(Button::Start, report.dButtons & START);
    add(Button::Back, report.dButtons & BACK);

    add(Button::A, report.a > PRESS_THRESHOLD);
    add(Button::B, report.b > PRESS_THRESHOLD);
    add(Button::X, report.x > PRESS_THRESHOLD);
    add(Button::Y, report.y > PRESS_THRESHOLD);
    add(Button::White, report.white > PRESS_THRESHOLD);
    add(Button::Black, report.black > PRESS_THRESHOLD);
    add(Button::LeftTrigger, report.l > PRESS_THRESHOLD);
    add(Button::RightTrigger, report.r > PRESS_THRESHOLD);
    return buttons;
}

} // namespace

void registerGamepadDriver()
{
    usbh_xid_init();
    usbh_install_xid_conn_callback(onConnect, onDisconnect);
}

void requestGamepadReports()
{
    for (const Pad& pad : pads) {
        if (pad.device)
            usbh_xid_read(pad.device, 0, reinterpret_cast<void*>(onReport)); // does nothing while a request is pending
    }
}

ButtonSet readGamepadButtons()
{
    ButtonSet buttons;
    for (const Pad& pad : pads) {
        // Keeps the interrupt from changing the report halfway through the copy.
        const KIRQL previousLevel = KeRaiseIrqlToDpcLevel();
        const xid_gamepad_in report = pad.report;
        KfLowerIrql(previousLevel);

        buttons.addAll(toButtons(report));
    }

    return buttons;
}
