#pragma once

#include <cstdio>
#include <cstdlib>

namespace ZTest {
inline int failures = 0;

inline void check(bool condition, const char* what) {
    std::printf("%s %s\n", condition ? "ok:  " : "FAIL:", what);
    if (!condition) ++failures;
}

#ifdef Z_TEST_SANITIZED
inline constexpr bool sanitized = true;
#else
inline constexpr bool sanitized = false;
#endif

// speed targets don't hold in a sanitizer build, everything else still does
inline void speedCheck(bool condition, const char* what) {
    if (sanitized) {
        std::printf("skip: %s (sanitizer build)\n", what);
        return;
    }
    check(condition, what);
}

[[noreturn]] inline void fail(const char* expression, const char* file, int line) {
    std::fprintf(stderr, "[FAIL] %s:%d: %s\n", file, line, expression);
    std::fflush(stderr);
    std::abort();
}
} // namespace ZTest

// unlike assert, a required setup operation must also run in a release build
#define Z_REQUIRE(expression) \
    do { \
        if (!(expression)) ZTest::fail(#expression, __FILE__, __LINE__); \
    } while (false)
