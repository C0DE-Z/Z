#pragma once

#include <cstdio>
#include <cstdlib>

namespace ZTest {
inline int failures = 0;

inline void check(bool condition, const char* what) {
    std::printf("%s %s\n", condition ? "ok:  " : "FAIL:", what);
    if (!condition) ++failures;
}

[[noreturn]] inline void fail(const char* expression, const char* file, int line) {
    std::fprintf(stderr, "[FAIL] %s:%d: %s\n", file, line, expression);
    std::fflush(stderr);
    std::abort();
}
} // namespace ZTest

// Unlike assert, a required setup operation must also run in a release build.
#define Z_REQUIRE(expression) \
    do { \
        if (!(expression)) ZTest::fail(#expression, __FILE__, __LINE__); \
    } while (false)
