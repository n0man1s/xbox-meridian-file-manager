// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests when a button that is held counts as pressed again.

#include "ui/button_reader.h"

#include "check.h"

namespace {

const ButtonSet NONE;
const ButtonSet A = {Button::A};
const ButtonSet DOWN = {Button::Down};
const ButtonSet SHIFT = {Button::White};

const Repetition ONLY_MOVING;

Repetition withA()
{
    Repetition repetition;
    repetition.buttons.add(Button::A);
    repetition.delayMs = 300;
    return repetition;
}

void testDelay(uint32_t start)
{
    ButtonReader reader;
    CHECK(reader.update(A, withA(), start) == A);
    CHECK(reader.update(A, withA(), start + 299) == NONE);
    CHECK(reader.update(A, withA(), start + 300) == A);
    CHECK(reader.update(A, withA(), start + 359) == NONE);
    CHECK(reader.update(A, withA(), start + 360) == A);

    CHECK(reader.update(NONE, withA(), start + 420) == NONE);
    CHECK(reader.update(A, withA(), start + 421) == A); // a new press
    CHECK(reader.update(A, withA(), start + 481) == NONE);

    // Usually only the directions repeat.
    CHECK(reader.update(DOWN, ONLY_MOVING, start + 500) == DOWN);
    CHECK(reader.update(DOWN, ONLY_MOVING, start + 899) == NONE);
    CHECK(reader.update(DOWN, ONLY_MOVING, start + 900) == DOWN);
    CHECK(reader.update(A, ONLY_MOVING, start + 1000) == A);
    CHECK(reader.update(A, ONLY_MOVING, start + 9000) == NONE);
}

// A button only repeats if that was allowed all the time since it was pressed.
void testChange()
{
    ButtonReader reader;
    CHECK(reader.update(A, ONLY_MOVING, 0) == A);
    CHECK(reader.update(A, withA(), 1000) == NONE);

    CHECK(reader.update(NONE, withA(), 1100) == NONE);
    CHECK(reader.update(A, withA(), 1200) == A);
    CHECK(reader.update(A, withA(), 1500) == A);

    CHECK(reader.update(A, ONLY_MOVING, 1600) == NONE);
    CHECK(reader.update(A, withA(), 1700) == NONE);
}

void testTwoButtons()
{
    ButtonReader reader;
    ButtonSet both = A;
    both.addAll(SHIFT);

    CHECK(reader.update(A, withA(), 0) == A);
    CHECK(reader.update(both, withA(), 290) == SHIFT); // and A has to wait again
    CHECK(reader.update(both, withA(), 589) == NONE);
    CHECK(reader.update(both, withA(), 590) == A);
    CHECK(reader.update(SHIFT, withA(), 650) == NONE);
}

} // namespace

int main()
{
    testDelay(1000);
    testDelay(uint32_t(-350)); // the clock wraps around meanwhile
    testChange();
    testTwoButtons();
}
