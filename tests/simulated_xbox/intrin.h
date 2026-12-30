// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>

// Instructions of the processor that work on `count` times 32 bits, one after the other from the start.
// An unsigned long has that size on the Xbox, but not on every PC.
inline void __movsd(unsigned long* target, const unsigned long* source, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        uint32_t word;
        __builtin_memcpy(&word, reinterpret_cast<const uint8_t*>(source) + 4 * i, 4);
        __builtin_memcpy(reinterpret_cast<uint8_t*>(target) + 4 * i, &word, 4);
    }
}

inline void __stosd(unsigned long* target, unsigned long value, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        const uint32_t word = uint32_t(value);
        __builtin_memcpy(reinterpret_cast<uint8_t*>(target) + 4 * i, &word, 4);
    }
}
