// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests how the program copies, fills and compares memory on the Xbox. A mistake there would spoil everything else.

#include "check.h"
#include "core/byte_order.h"

#include <algorithm>
#include <cstring>
#include <intrin.h>
#include <random>
#include <vector>

// The PC has its own ones, so these get other names here.
#define memcpy xboxMemcpy
#define memmove xboxMemmove
#define memset xboxMemset
#define memcmp xboxMemcmp
#include "xbox/memory.cpp"
#undef memcpy
#undef memmove
#undef memset
#undef memcmp

namespace {

using Bytes = std::vector<uint8_t>;

constexpr int LONGEST = 70;
constexpr int MARGIN = 80; // around the bytes in question, to see that nothing else changes
constexpr int ALIGNMENTS = 4;

std::mt19937 generator(1);

Bytes randomBytes()
{
    Bytes bytes(MARGIN + LONGEST + MARGIN);
    std::generate(bytes.begin(), bytes.end(), [] { return uint8_t(generator()); });
    return bytes;
}

void testCopy(int size, int from, int to)
{
    const Bytes source = randomBytes();
    Bytes target = randomBytes();
    Bytes expected = target;
    std::copy_n(&source[from], size, &expected[to]);

    CHECK(xboxMemcpy(&target[to], &source[from], size) == &target[to]);
    CHECK(target == expected);
}

void testMove(int size, int from, int to)
{
    Bytes bytes = randomBytes();
    const Bytes before = bytes;
    Bytes expected = bytes;
    std::copy_n(&before[from], size, &expected[to]);

    CHECK(xboxMemmove(&bytes[to], &bytes[from], size) == &bytes[to]);
    CHECK(bytes == expected);
}

void testFill(int size, int to, int value)
{
    Bytes bytes = randomBytes();
    Bytes expected = bytes;
    std::fill_n(&expected[to], size, uint8_t(value));

    CHECK(xboxMemset(&bytes[to], value, size) == &bytes[to]);
    CHECK(bytes == expected);
}

void testComparison(int size, int from, int to)
{
    const Bytes left = randomBytes();
    Bytes right = randomBytes(); // differs in front of the bytes in question and behind them, too
    std::copy_n(&left[from], size, &right[to]);

    CHECK(xboxMemcmp(&left[from], &right[to], size) == 0);

    for (int i = size - 1; i >= 0; --i) { // what counts is the first difference
        right[to + i] = uint8_t(left[from + i] + 1 + generator() % 255);
        CHECK((xboxMemcmp(&left[from], &right[to], size) < 0) == (left[from + i] < right[to + i]));
        CHECK(xboxMemcmp(&left[from], &right[to], size) != 0);
    }
}

} // namespace

int main()
{
    for (int size = 0; size <= LONGEST; ++size) {
        for (int from = MARGIN; from < MARGIN + ALIGNMENTS; ++from) {
            for (int to = MARGIN; to < MARGIN + ALIGNMENTS; ++to) {
                testCopy(size, from, to);
                testComparison(size, from, to);
            }

            for (int to = 0; to <= 2 * MARGIN; ++to)
                testMove(size, from, to);

            testFill(size, from, int(generator() % 1024) - 512);
        }
    }
}
