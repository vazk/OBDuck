#include "obduck_test.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

namespace obduck {
namespace test {
namespace {

struct TestCase {
    const char* name = nullptr;
    TestFunction function = nullptr;
};

std::vector<TestCase>& test_registry() {
    static std::vector<TestCase> registry;
    return registry;
}

int& current_test_failure_count() {
    static int failure_count = 0;
    return failure_count;
}

}  // namespace

void register_test(const char* name, TestFunction function) {
    test_registry().push_back(TestCase{name, function});
}

void report_failure(const char* file, int line, const std::string& detail) {
    current_test_failure_count() = current_test_failure_count() + 1;
    std::printf("      %s:%d: %s\n", file, line, detail.c_str());
}

int run_all_tests(int argc, char** argv) {
    const char* filter = (argc > 1) ? argv[1] : nullptr;

    int run_count = 0;
    int failed_count = 0;

    for (const TestCase& test_case : test_registry()) {
        if (filter != nullptr && std::strstr(test_case.name, filter) == nullptr) {
            continue;
        }

        run_count = run_count + 1;
        current_test_failure_count() = 0;
        test_case.function();

        if (current_test_failure_count() == 0) {
            std::printf("  pass  %s\n", test_case.name);
        } else {
            failed_count = failed_count + 1;
            std::printf("  FAIL  %s\n", test_case.name);
        }
    }

    if (run_count == 0) {
        std::printf("no tests ran%s%s\n", (filter != nullptr) ? " for filter " : "",
                    (filter != nullptr) ? filter : "");
        return 2;
    }

    std::printf("%d run, %d failed\n", run_count, failed_count);
    return (failed_count == 0) ? 0 : 1;
}

}  // namespace test
}  // namespace obduck

int main(int argc, char** argv) {
    return obduck::test::run_all_tests(argc, argv);
}
