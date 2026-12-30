// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <vector>

// The picture that a program for the Xbox carries with it for dashboards.
struct TitleImage {
    static constexpr int SIZE = 64; // both width and height, in pixels

    std::vector<uint32_t> pixels; // 0xAARRGGBB, row by row. Empty if there is no picture.

    bool isEmpty() const { return pixels.empty(); }
};

// Reads the picture as it is in the file of a program: a texture, nearly always with 128x128 pixels, which is scaled to
// the size above. The picture stays empty if the data is damaged, or has a format that programs hardly ever use.
TitleImage decodeTitleImage(const std::vector<uint8_t>& resource);
