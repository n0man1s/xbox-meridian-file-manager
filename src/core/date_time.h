// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

// Calendar time exactly as stored by the file system. No time zone is applied,
// so a copied file shows the same clock time on both drives.
struct DateTime {
    uint16_t year = 0; // 0 means "unknown"
    uint8_t month = 0;
    uint8_t day = 0;
    uint8_t hour = 0;
    uint8_t minute = 0;
    uint8_t second = 0;

    bool isKnown() const { return year != 0; }
};

// FAT and FATX pack times the same way but count years from 1980 and 2000.
struct PackedDateTime {
    uint16_t date = 0;
    uint16_t time = 0;
};

constexpr uint16_t FAT_FIRST_YEAR = 1980;
constexpr uint16_t FATX_FIRST_YEAR = 2000;

PackedDateTime packDateTime(const DateTime& value, uint16_t firstYear);
DateTime unpackDateTime(PackedDateTime packed, uint16_t firstYear);

// NTFS and the kernel of the Xbox count intervals of 100 nanoseconds since the start of 1601.
uint64_t toFileTime(const DateTime& value); // 0 for an unknown time
DateTime fromFileTime(uint64_t fileTime);

// Implemented once per platform.
DateTime currentDateTime();
