#pragma once

#include <string>

// Checks that this machine cannot run, such as kDelegated without a CPU of its own for the
// service's worker. A test case calls not_run() and returns; if every test case passed,
// tests/catch2_main.cpp then prints what did not run and exits with status 77, which CTest
// reports as skipped, not passed.

namespace test_support {

void not_run(const std::string& what);

}  // namespace test_support
