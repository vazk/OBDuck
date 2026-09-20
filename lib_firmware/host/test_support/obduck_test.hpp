#pragma once

// Minimal host test harness for lib_firmware.
//
// Deliberately dependency-free: no GoogleTest, no Catch2, no network fetch at configure
// time. A W0 test rig that cannot be built offline is not a foundation. Replacing it with a
// real framework later is a contained change - only this header and obduck_test_main.cpp
// know how a test is registered.
//
// Usage:
//
//     #include "obduck_test.hpp"
//
//     OBDUCK_TEST(two_plus_two_is_four) {
//         OBDUCK_CHECK_EQ(2 + 2, 4);
//     }
//
// Each test executable links obduck_test_main, which supplies main(). Pass a substring as
// argv[1] to run only the matching tests.

#include <cstddef>
#include <sstream>
#include <string>

namespace obduck {
namespace test {

using TestFunction = void (*)();

void register_test(const char* name, TestFunction function);

// Records a failure against the test currently running.
void report_failure(const char* file, int line, const std::string& detail);

int run_all_tests(int argc, char** argv);

class TestRegistrar {
public:
    TestRegistrar(const char* name, TestFunction function) {
        register_test(name, function);
    }
};

template <typename ValueType>
std::string describe_value(const ValueType& value) {
    std::ostringstream stream;
    stream << value;
    return stream.str();
}

}  // namespace test
}  // namespace obduck

#define OBDUCK_TEST(test_name)                                                                  \
    static void test_name();                                                                    \
    static obduck::test::TestRegistrar obduck_registrar_for_##test_name(#test_name, test_name); \
    static void test_name()

#define OBDUCK_CHECK(condition)                                                                 \
    do {                                                                                        \
        if (!(condition)) {                                                                     \
            obduck::test::report_failure(__FILE__, __LINE__, "expected: " #condition);          \
            return;                                                                             \
        }                                                                                       \
    } while (false)

#define OBDUCK_CHECK_EQ(actual, expected)                                                       \
    do {                                                                                        \
        const auto obduck_actual_value = (actual);                                              \
        const auto obduck_expected_value = (expected);                                          \
        if (!(obduck_actual_value == obduck_expected_value)) {                                  \
            obduck::test::report_failure(                                                       \
                __FILE__, __LINE__,                                                             \
                std::string(#actual) + " == " + #expected + " (actual " +                       \
                    obduck::test::describe_value(obduck_actual_value) + ", expected " +         \
                    obduck::test::describe_value(obduck_expected_value) + ")");                 \
            return;                                                                             \
        }                                                                                       \
    } while (false)
