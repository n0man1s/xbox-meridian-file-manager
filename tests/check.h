// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/status.h"

#include <cstdio>
#include <cstdlib>

// Minimal test support: a failed check prints its place and ends the program,
// which fails the test run.
inline void reportFailure(const char* expression, const char* file, int line)
{
    std::fprintf(stderr, "%s:%d: check failed: %s\n", file, line, expression);
    std::exit(1);
}

#define CHECK(condition)                                   \
    do {                                                   \
        if (!(condition))                                  \
            reportFailure(#condition, __FILE__, __LINE__); \
    } while (false)

#define CHECK_STATUS(expected, call)                                      \
    do {                                                                  \
        const Status actualStatus = (call);                               \
        if (actualStatus != (expected)) {                                 \
            std::fprintf(stderr, "got \"%s\"\n", describe(actualStatus)); \
            reportFailure(#call " == " #expected, __FILE__, __LINE__);    \
        }                                                                 \
    } while (false)

#define CHECK_OK(call) CHECK_STATUS(Status::Ok, call)
