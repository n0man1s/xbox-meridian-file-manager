// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <windows.h>

// The kernel functions that drive_manager.cpp and television.cpp use, for an Xbox whose disc tray is empty.
typedef int BOOL;
typedef long NTSTATUS;
typedef void* PVOID;

struct ANSI_STRING {
    const char* text;
};

#define NT_SUCCESS(status) ((status) >= 0)

inline NTSTATUS HalReadSMCTrayState(ULONG* state, ULONG* changes)
{
    *state = 0x40; // no disc
    *changes = 0;
    return 0;
}

inline void RtlInitAnsiString(ANSI_STRING* string, const char* text)
{
    string->text = text;
}

inline void IoDismountVolumeByName(ANSI_STRING*)
{}

// The television's test implements this.
void AvSendTVEncoderOption(PVOID registers, ULONG option, ULONG parameter, ULONG* result);
