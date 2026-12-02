#include "test_harness.hpp"

#include <cstdio>

int main() {
    int passed = 0;
    int failed = 0;

    for (const auto& tc : p5psp::test::registry()) {
        const int before = p5psp::test::current_failures();
        tc.fn();
        if (p5psp::test::current_failures() == before) {
            std::printf("[PASS] %s\n", tc.name);
            ++passed;
        } else {
            std::printf("[FAIL] %s\n", tc.name);
            ++failed;
        }
    }

    std::printf("Summary: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
