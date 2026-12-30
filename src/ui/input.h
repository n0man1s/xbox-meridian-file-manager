// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <initializer_list>

enum class Button : uint8_t {
    Up,
    Down,
    Left,
    Right,
    A,
    B,
    X,
    Y,
    White,
    Black,
    LeftTrigger,
    RightTrigger,
    LeftStick, // pressed down like a button
    Start,
    Back,
};

class ButtonSet {
public:
    ButtonSet() = default;

    ButtonSet(std::initializer_list<Button> buttons)
    {
        for (const Button button : buttons)
            add(button);
    }

    void add(Button button) { bits_ |= bitOf(button); }
    void addAll(ButtonSet other) { bits_ |= other.bits_; }
    bool has(Button button) const { return bits_ & bitOf(button); }
    bool isEmpty() const { return bits_ == 0; }

    // Buttons in this set that are missing from `other`.
    ButtonSet without(ButtonSet other) const
    {
        ButtonSet result;
        result.bits_ = bits_ & uint16_t(~other.bits_);
        return result;
    }

    // Buttons that are in both sets.
    ButtonSet sharedWith(ButtonSet other) const
    {
        ButtonSet result;
        result.bits_ = bits_ & other.bits_;
        return result;
    }

    bool operator==(ButtonSet other) const { return bits_ == other.bits_; }

private:
    static uint16_t bitOf(Button button) { return uint16_t(1u << unsigned(button)); }

    uint16_t bits_ = 0;
};
