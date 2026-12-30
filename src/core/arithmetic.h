// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

constexpr bool isPowerOfTwo(uint32_t value)
{
    return value != 0 && (value & (value - 1)) == 0;
}

// The next multiple of `unit`, or `value` itself if it is one.
constexpr uint64_t roundUp(uint64_t value, uint32_t unit)
{
    return (value + unit - 1) / unit * unit;
}
