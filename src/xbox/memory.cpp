// SPDX-License-Identifier: GPL-3.0-or-later
//
// The functions of the C library that copy, fill and compare memory. Those of nxdk go byte by byte. That is slow for
// everything that is in a cache, and even slower for what a USB drive has sent, because that arrives in uncached
// memory, where the processor has to wait for every single access. These go by 32 bits. The linker prefers them,
// because it only looks into the libraries for what is still missing.

#include "core/byte_order.h"

#include <cstring>
#include <intrin.h>

namespace {
constexpr size_t WORD_BYTES = 4;
}

extern "C" void* memcpy(void* target, const void* source, size_t size)
{
    auto* const to = static_cast<uint8_t*>(target);
    const auto* const from = static_cast<const uint8_t*>(source);
    __movsd(static_cast<unsigned long*>(target), static_cast<const unsigned long*>(source), size / WORD_BYTES);

    for (size_t i = size - size % WORD_BYTES; i < size; ++i)
        to[i] = from[i];

    return target;
}

extern "C" void* memmove(void* target, const void* source, size_t size)
{
    auto* const to = static_cast<uint8_t*>(target);
    const auto* const from = static_cast<const uint8_t*>(source);
    if (to <= from || to >= from + size)
        return memcpy(target, source, size); // never overwrites what it has not read yet

    for (; size >= WORD_BYTES; size -= WORD_BYTES)
        writeLittleEndian(to + size - WORD_BYTES, readLittleEndian<uint32_t>(from + size - WORD_BYTES));

    for (; size > 0; --size)
        to[size - 1] = from[size - 1];

    return target;
}

extern "C" void* memset(void* target, int value, size_t size)
{
    auto* const to = static_cast<uint8_t*>(target);
    const uint8_t byte = uint8_t(value);
    __stosd(static_cast<unsigned long*>(target), byte * 0x01010101u, size / WORD_BYTES);

    for (size_t i = size - size % WORD_BYTES; i < size; ++i)
        to[i] = byte;

    return target;
}

extern "C" int memcmp(const void* left, const void* right, size_t size)
{
    const auto* const a = static_cast<const uint8_t*>(left);
    const auto* const b = static_cast<const uint8_t*>(right);
    size_t i = 0;
    while (size - i >= WORD_BYTES && readLittleEndian<uint32_t>(a + i) == readLittleEndian<uint32_t>(b + i))
        i += WORD_BYTES;

    while (i < size && a[i] == b[i])
        ++i;

    return i < size ? a[i] - b[i] : 0;
}
