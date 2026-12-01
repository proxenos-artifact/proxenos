// Catch2's implementation and the main of every C++ test: Catch2's exit status, or 77 when
// every test case passed but some checks did not run on this machine (not_run.hpp).
#define CATCH_CONFIG_RUNNER
#include <cstdio>
#include <string>
#include <vector>

#include "catch2/catch.hpp"
#include "not_run.hpp"

namespace {

constexpr int kSkipped = 77;  // SKIP_RETURN_CODE in tests/CMakeLists.txt

std::vector<std::string>& not_run_checks() {
    static std::vector<std::string> checks;
    return checks;
}

}  // namespace

void test_support::not_run(const std::string& what) { not_run_checks().push_back(what); }

int main(int argc, char* argv[]) {
    const int status = Catch::Session().run(argc, argv);
    if (status != 0 || not_run_checks().empty()) {
        return status;
    }
    for (const auto& what : not_run_checks()) {
        std::fprintf(stderr, "skipped: %s\n", what.c_str());
    }
    return kSkipped;
}
