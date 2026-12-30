// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/date_time.h"

#include <xboxkrnl/xboxkrnl.h>

DateTime currentDateTime()
{
    LARGE_INTEGER now;
    KeQuerySystemTime(&now);
    return fromFileTime(uint64_t(now.QuadPart));
}
