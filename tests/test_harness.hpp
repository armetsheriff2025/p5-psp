#pragma once

#include <cstdint>
#include <cstdio>
#include <vector>

namespace p5psp::test {

struct TestCase {
    const char* name;
    void (*fn)();
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

inline int& current_failures() {
    static int failures = 0;
    return failures;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        registry().push_back(TestCase{name, fn});
    }
};

}  // namespace p5psp::test

#define P5_TEST(name)                                                     \
    static void test_fn_##name();                                         \
    static ::p5psp::test::Registrar reg_##name{#name, &test_fn_##name};   \
    static void test_fn_##name()

#define P5_EXPECT_EQ(lhs, rhs)                                                           \
    do {                                                                                 \
        const auto lval_ = (lhs);                                                        \
        const auto rval_ = (rhs);                                                        \
        if (lval_ != rval_) {                                                            \
            std::fprintf(stderr, "FAIL %s:%d: %s != %s (%lld vs %lld)\n",                \
                         __FILE__, __LINE__, #lhs, #rhs,                                 \
                         static_cast<long long>(lval_), static_cast<long long>(rval_));  \
            ++::p5psp::test::current_failures();                                         \
        }                                                                                \
    } while (0)

#define P5_EXPECT_TRUE(cond)                                                \
    do {                                                                    \
        if (!(cond)) {                                                      \
            std::fprintf(stderr, "FAIL %s:%d: %s is false\n",               \
                         __FILE__, __LINE__, #cond);                        \
            ++::p5psp::test::current_failures();                            \
        }                                                                   \
    } while (0)
