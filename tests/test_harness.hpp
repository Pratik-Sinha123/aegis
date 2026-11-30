#pragma once

// Minimal dependency-free test harness. GoogleTest is the planned migration
// target once the build environment provides it; until then this keeps the
// suite deterministic and zero-dependency. Tests are registered via
// AEGIS_TEST and run by main() calling aegis::test::run_all().

#include <cstdio>
#include <vector>

namespace aegis::test {

struct TestCase {
  const char* name;
  void (*fn)();
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> r;
  return r;
}

inline int& check_failures() {
  static int failures = 0;
  return failures;
}

inline void register_case(const char* name, void (*fn)()) {
  registry().push_back(TestCase{name, fn});
}

inline int run_all() {
  int failed_cases = 0;
  for (const TestCase& t : registry()) {
    const int before = check_failures();
    t.fn();
    const bool ok = (check_failures() == before);
    std::printf("%s %s\n", ok ? "  PASS" : ">>FAIL", t.name);
    if (!ok) ++failed_cases;
  }
  std::printf("%zu cases, %d failed\n", registry().size(), failed_cases);
  std::fflush(stdout);
  return (failed_cases == 0) ? 0 : 1;
}

}  // namespace aegis::test

#define AEGIS_TEST(Name)                                                  \
  static void Name();                                                     \
  static const int Name##_registered = [] {                               \
    aegis::test::register_case(#Name, &Name);                              \
    return 0;                                                             \
  }();                                                                    \
  static void Name()

#define CHECK(cond)                                                       \
  do {                                                                    \
    if (!(cond)) {                                                        \
      ++aegis::test::check_failures();                                    \
      std::printf("    CHECK failed: %s (%s:%d)\n", #cond, __FILE__,      \
                  __LINE__);                                              \
    }                                                                     \
  } while (0)
