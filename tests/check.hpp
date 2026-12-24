// The one macro the tests share.
#pragma once

#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

inline std::uint64_t random_step = 0;  // printed on failure, 0 during the unit tests

// Unlike assert, this also runs in Release builds.
#define CHECK(condition)                                                                    \
    do {                                                                                    \
        if (!(condition)) {                                                                 \
            std::printf("FAILED %s:%d: %s (random command %" PRIu64 ")\n", __FILE__, __LINE__, \
                        #condition, random_step);                                           \
            std::exit(1);                                                                   \
        }                                                                                   \
    } while (false)
