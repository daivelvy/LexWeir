#pragma once

#if defined(LEXWEIR_HAS_GTEST)
#include <gtest/gtest.h>
#else

#include <cstdio>
#include <exception>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace lexweir::guards::harness {

struct TestCase {
  std::string suite;
  std::string name;
  std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> tests;
  return tests;
}

inline int& current_test_failures() {
  static thread_local int count = 0;
  return count;
}

struct Registrar {
  Registrar(const char* suite, const char* name, std::function<void()> fn) {
    registry().push_back(TestCase{suite, name, std::move(fn)});
  }
};

struct FatalAssertionFailure final : public std::exception {
  const char* what() const noexcept override { return "fatal guard test assertion"; }
};

class FailMessageStream {
 public:
  FailMessageStream(const char* file, int line, std::string expr, bool fatal)
      : file_(file), line_(line), expr_(std::move(expr)), fatal_(fatal) {}

  ~FailMessageStream() noexcept(false) {
    ++current_test_failures();
    std::cerr << "  [FAILURE] " << file_ << ":" << line_ << ": " << expr_;
    const std::string extra = extra_.str();
    if (!extra.empty()) {
      std::cerr << "\n" << extra;
    }
    std::cerr << "\n";
    if (fatal_) {
      throw FatalAssertionFailure{};
    }
  }

  template <typename T>
  FailMessageStream& operator<<(const T& val) {
    extra_ << val;
    return *this;
  }

 private:
  const char* file_;
  int line_;
  std::string expr_;
  bool fatal_;
  std::ostringstream extra_;
};

struct Voidify {
  void operator&(const FailMessageStream&) const noexcept {}
};

inline int run_all_tests() {
  int passed = 0;
  int failed = 0;
  std::cout << "[==========] Running " << registry().size()
            << " guard test(s) (standalone C++20 harness).\n";
  for (const auto& tc : registry()) {
    current_test_failures() = 0;
    std::cout << "[ RUN      ] " << tc.suite << "." << tc.name << "\n";
    try {
      tc.fn();
    } catch (const FatalAssertionFailure&) {
      // Already counted and printed
    } catch (const std::exception& ex) {
      ++current_test_failures();
      std::cerr << "  [EXCEPTION] Unhandled std::exception: " << ex.what() << "\n";
    } catch (...) {
      ++current_test_failures();
      std::cerr << "  [EXCEPTION] Unhandled unknown exception\n";
    }

    if (current_test_failures() == 0) {
      ++passed;
      std::cout << "[       OK ] " << tc.suite << "." << tc.name << "\n";
    } else {
      ++failed;
      std::cout << "[  FAILED  ] " << tc.suite << "." << tc.name << "\n";
    }
  }
  std::cout << "[==========] " << (passed + failed) << " test(s) ran: "
            << passed << " passed, " << failed << " failed.\n";
  return failed == 0 ? 0 : 1;
}

}  // namespace lexweir::guards::harness

#define TEST(suite, name)                                                     \
  static void lexweir_test_##suite##_##name();                                \
  static ::lexweir::guards::harness::Registrar                                \
      lexweir_reg_##suite##_##name(#suite, #name,                             \
                                   &lexweir_test_##suite##_##name);           \
  static void lexweir_test_##suite##_##name()

#define EXPECT_TRUE(cond)                                                     \
  switch (0)                                                                  \
  case 0:                                                                     \
  default:                                                                    \
    if (static_cast<bool>(cond)) {                                            \
    } else                                                                    \
      ::lexweir::guards::harness::Voidify{} &                                 \
          ::lexweir::guards::harness::FailMessageStream(                      \
              __FILE__, __LINE__, "Expected true: " #cond, false)

#define ASSERT_TRUE(cond)                                                     \
  switch (0)                                                                  \
  case 0:                                                                     \
  default:                                                                    \
    if (static_cast<bool>(cond)) {                                            \
    } else                                                                    \
      ::lexweir::guards::harness::Voidify{} &                                 \
          ::lexweir::guards::harness::FailMessageStream(                      \
              __FILE__, __LINE__, "Assertion failed: " #cond, true)

#define EXPECT_FALSE(cond) EXPECT_TRUE(!(cond))
#define ASSERT_FALSE(cond) ASSERT_TRUE(!(cond))

#define EXPECT_EQ(lhs, rhs)                                                   \
  switch (0)                                                                  \
  case 0:                                                                     \
  default:                                                                    \
    if ((lhs) == (rhs)) {                                                     \
    } else                                                                    \
      ::lexweir::guards::harness::Voidify{} &                                 \
          ::lexweir::guards::harness::FailMessageStream(                      \
              __FILE__, __LINE__, "Expected equality: " #lhs " == " #rhs, false)

#define ASSERT_EQ(lhs, rhs)                                                   \
  switch (0)                                                                  \
  case 0:                                                                     \
  default:                                                                    \
    if ((lhs) == (rhs)) {                                                     \
    } else                                                                    \
      ::lexweir::guards::harness::Voidify{} &                                 \
          ::lexweir::guards::harness::FailMessageStream(                      \
              __FILE__, __LINE__, "Assertion equality failed: " #lhs " == " #rhs, true)

#endif  // defined(LEXWEIR_HAS_GTEST)
