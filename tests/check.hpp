// SPDX-License-Identifier: MIT
// A tiny test harness: TEST(name) { CHECK(condition); CHECK_NEAR(a, b, tolerance); }
#pragma once

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace check {

struct Test {
    const char* name;
    void (*run)();
};
inline std::vector<Test>& tests() {
    static std::vector<Test> all;
    return all;
}
inline int& failures() {
    static int count = 0;
    return count;
}
struct Register {
    Register(const char* name, void (*run)()) { tests().push_back({name, run}); }
};
inline void fail(const char* file, int line, const char* text) {
    std::printf("  FAILED %s:%d: %s\n", file, line, text);
    ++failures();
}

// With an argument, runs only the tests whose name contains it.
inline int runAll(int argc, char** argv) {
    int ran = 0;
    for (const Test& t : tests()) {
        if (argc > 1 && std::strstr(t.name, argv[1]) == nullptr) continue;
        std::printf("%s\n", t.name);
        t.run();
        ++ran;
    }
    std::printf("%d tests, %d failures\n", ran, failures());
    return failures() == 0 && ran > 0 ? 0 : 1;
}

}  // namespace check

#define TEST(name)                                                \
    static void test_##name();                                    \
    static const check::Register reg_##name(#name, &test_##name); \
    static void test_##name()

#define CHECK(condition)                                               \
    do {                                                               \
        if (!(condition)) check::fail(__FILE__, __LINE__, #condition); \
    } while (false)

#define CHECK_NEAR(actual, expected, tolerance)                                                       \
    do {                                                                                              \
        const double a_ = static_cast<double>(actual), e_ = static_cast<double>(expected);            \
        if (!(std::fabs(a_ - e_) <= static_cast<double>(tolerance))) {                                \
            char text_[256];                                                                          \
            std::snprintf(text_, sizeof(text_), "%s is %.6g, expected %.6g +- %.3g", #actual, a_, e_, \
                          static_cast<double>(tolerance));                                            \
            check::fail(__FILE__, __LINE__, text_);                                                   \
        }                                                                                             \
    } while (false)
