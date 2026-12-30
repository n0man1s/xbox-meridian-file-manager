// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/input.h"

// Which buttons repeat while they are held, and how long after the press that begins.
struct Repetition {
    ButtonSet buttons = {Button::Up,    Button::Down,        Button::Left,
                         Button::Right, Button::LeftTrigger, Button::RightTrigger};
    uint32_t delayMs = 400;
};

// Turns the buttons that are held down into single presses.
class ButtonReader {
public:
    ButtonSet update(ButtonSet held, const Repetition& repetition, uint32_t milliseconds);

private:
    ButtonSet held_;
    ButtonSet repeating_; // those of held_ that have been allowed to repeat ever since they were pressed
    uint32_t nextRepeat_ = 0;
};
