// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/button_reader.h"

namespace {

constexpr uint32_t REPEAT_MS = 60;

} // namespace

ButtonSet ButtonReader::update(ButtonSet held, const Repetition& repetition, uint32_t milliseconds)
{
    const ButtonSet pressed = held.without(held_);
    held_ = held;
    repeating_.addAll(pressed);
    repeating_ = repeating_.sharedWith(held).sharedWith(repetition.buttons);

    if (!pressed.isEmpty()) {
        nextRepeat_ = milliseconds + repetition.delayMs;
        return pressed;
    }

    const bool isRepeatDue = int32_t(milliseconds - nextRepeat_) >= 0; // holds when the clock wraps around, too
    if (!isRepeatDue)
        return {};

    nextRepeat_ = milliseconds + REPEAT_MS;
    return repeating_;
}
