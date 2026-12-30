// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <xboxkrnl/xboxkrnl.h>

// The part of nxdk's <hal/video.h> that television.cpp uses. The test implements the functions.
constexpr unsigned VIDEO_BASE = 0xFD000000;
constexpr int REFRESH_DEFAULT = 0;

#define VIDEOREG8(address) simulatedVideoRegister(address)
unsigned char& simulatedVideoRegister(unsigned address);

DWORD XVideoGetEncoderSettings();
BOOL XVideoSetMode(int width, int height, int bitsPerPixel, int refresh);
unsigned char* XVideoGetFB();
void XVideoWaitForVBlank();
void XVideoFlushFB();
