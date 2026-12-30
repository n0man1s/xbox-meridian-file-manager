// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/canvas.h"

#include <cstdint>
#include <vector>

// Brings the canvas to the television, enlarged to the size of the picture.
class Television {
public:
    // Stays in the mode that the program before this one has left behind, usually the dashboard. Some
    // televisions stay dark for many seconds after a change. Without a usable mode, it becomes 640x480.
    Television();

    // Starts together with a new frame. The rest of the picture stays as it is.
    void show(const Canvas& canvas, const Rect& area);

    void waitForNextFrame();

private:
    // A row of the canvas, stretched to the width of the picture.
    struct WideRow {
        int canvasRow = NONE;
        std::vector<uint32_t> pixels;
    };

    static constexpr int NONE = -1;

    void drawRow(int row, int firstColumn, int endColumn);
    const uint32_t* widenedRow(int canvasRow, int firstColumn, int endColumn);

    std::vector<uint32_t> shown_; // the canvas as the television shows it

    // The place on the canvas for every column and row of the picture, counted in
    // half pixels: 6 is pixel 3, and 7 is the average of the pixels 3 and 4.
    std::vector<uint16_t> columns_;
    std::vector<uint16_t> rows_;

    WideRow wideRows_[2]; // the last one with an even and with an odd number
};
