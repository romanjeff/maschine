// Test helper in NI's style: CHECK(expr) prints the failing line; the exit status is the number of failures.
#pragma once

#include <cstdio>

inline int checkFailures = 0;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            printf("%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #condition); \
            ++checkFailures; \
        } \
    } while (false)
