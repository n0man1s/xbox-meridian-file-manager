// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/input.h"

// Installs the driver for Xbox controllers. Called by the USB host.
void registerGamepadDriver();

// Asks every controller for its next report. Called regularly by the USB host with the UsbLock held.
void requestGamepadReports();

// Buttons that are held down on any connected controller right now.
ButtonSet readGamepadButtons();
