// Test helper in NI's style: CHECK(expr) prints the failing line. A test returns checkExit(): 1 on any failure.
#pragma once

#include <cstdio>

inline int checkFailures = 0;

inline int checkExit() { return checkFailures ? 1 : 0; }  // not the count: 256 would wrap to 0

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            printf("%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #condition); \
            ++checkFailures; \
        } \
    } while (false)
