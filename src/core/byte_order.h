// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

// Unaligned little-endian fields inside sector buffers. Every platform this
// code runs on is little-endian, so a memcpy is all it takes. nxdk turns off the
// compiler's own knowledge of std::memcpy, so that would be a function call even
// for these few bytes. __builtin_memcpy is not.
template <typename T>
T readLittleEndian(const void* source)
{
    T value;
    __builtin_memcpy(&value, source, sizeof value);
    return value;
}

template <typename T>
void writeLittleEndian(void* target, T value)
{
    __builtin_memcpy(target, &value, sizeof value);
}

inline uint32_t readBigEndian32(const uint8_t* bytes)
{
    return uint32_t(bytes[0]) << 24 | uint32_t(bytes[1]) << 16 | uint32_t(bytes[2]) << 8 | bytes[3];
}

inline uint64_t readBigEndian64(const uint8_t* bytes)
{
    return uint64_t(readBigEndian32(bytes)) << 32 | readBigEndian32(bytes + 4);
}

inline void writeBigEndian32(uint8_t* bytes, uint32_t value)
{
    for (int i = 0; i < 4; ++i)
        bytes[i] = uint8_t(value >> (24 - 8 * i));
}
