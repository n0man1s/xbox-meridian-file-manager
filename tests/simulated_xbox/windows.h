// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <thread>
#include <vector>

// The few things of nxdk's <windows.h> that drive_manager.cpp and hard_drive.cpp use.
typedef unsigned long DWORD;
typedef unsigned long ULONG;
typedef void* HANDLE;

DWORD GetTickCount();

inline std::vector<std::thread> startedThreads; // for tests, which have to wait for their end

inline HANDLE CreateThread(void*, size_t, DWORD (*start)(void*), void* parameter, DWORD, DWORD*)
{
    startedThreads.emplace_back(start, parameter);
    return nullptr;
}

inline void CloseHandle(HANDLE)
{}
