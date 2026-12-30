// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/date_time.h"

#include <algorithm>

namespace {

constexpr int LAST_YEAR_OFFSET = 127; // seven bits

constexpr uint32_t FILE_TIME_FIRST_YEAR = 1601;
constexpr uint32_t FILE_TIME_LAST_YEAR = 9999; // later years do not fit on the screen
constexpr uint64_t FILE_TIME_PER_SECOND = 10000000;
constexpr uint32_t SECONDS_PER_DAY = 24 * 60 * 60;

// From the start of 1601 to the start of `year`.
constexpr uint32_t daysUntilYear(uint32_t year)
{
    const uint32_t years = year - FILE_TIME_FIRST_YEAR;
    return years * 365 + years / 4 - years / 100 + years / 400;
}

uint32_t daysInMonth(uint32_t year, uint32_t month)
{
    constexpr uint8_t DAYS[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool isLeapYear = daysUntilYear(year + 1) - daysUntilYear(year) == 366;
    return DAYS[month - 1] + (month == 2 && isLeapYear ? 1 : 0);
}

} // namespace

PackedDateTime packDateTime(const DateTime& value, uint16_t firstYear)
{
    if (value.year < firstYear)
        return {uint16_t(1 << 5 | 1), 0}; // 1 January of the first year, the oldest date that fits

    const int yearOffset = std::min(value.year - firstYear, LAST_YEAR_OFFSET);
    return {uint16_t(yearOffset << 9 | value.month << 5 | value.day),
            uint16_t(value.hour << 11 | value.minute << 5 | value.second / 2)};
}

DateTime unpackDateTime(PackedDateTime packed, uint16_t firstYear)
{
    DateTime value;
    value.month = packed.date >> 5 & 0x0F;
    value.day = packed.date & 0x1F;
    if (value.month < 1 || value.month > 12 || value.day < 1)
        return {};

    value.year = firstYear + (packed.date >> 9);
    value.hour = std::min(packed.time >> 11, 23);
    value.minute = std::min(packed.time >> 5 & 0x3F, 59);
    value.second = std::min((packed.time & 0x1F) * 2, 59);
    return value;
}

uint64_t toFileTime(const DateTime& value)
{
    if (value.year < FILE_TIME_FIRST_YEAR)
        return 0;

    uint32_t days = daysUntilYear(value.year) + value.day - 1;
    for (uint32_t month = 1; month < value.month; ++month)
        days += daysInMonth(value.year, month);

    const uint32_t seconds = (value.hour * 60u + value.minute) * 60u + value.second;
    return (uint64_t(days) * SECONDS_PER_DAY + seconds) * FILE_TIME_PER_SECOND;
}

DateTime fromFileTime(uint64_t fileTime)
{
    const uint64_t allSeconds = fileTime / FILE_TIME_PER_SECOND;
    const uint64_t allDays = allSeconds / SECONDS_PER_DAY;
    if (fileTime == 0 || allDays >= daysUntilYear(FILE_TIME_LAST_YEAR + 1))
        return {};

    uint32_t days = uint32_t(allDays);
    uint32_t year = FILE_TIME_FIRST_YEAR + days / 366; // at most a few years too early
    while (days >= daysUntilYear(year + 1))
        ++year;

    days -= daysUntilYear(year);
    uint32_t month = 1;
    for (; days >= daysInMonth(year, month); ++month)
        days -= daysInMonth(year, month);

    const uint32_t seconds = uint32_t(allSeconds % SECONDS_PER_DAY);
    return {
        uint16_t(year),        uint8_t(month), uint8_t(days + 1), uint8_t(seconds / 3600), uint8_t(seconds / 60 % 60),
        uint8_t(seconds % 60),
    };
}
