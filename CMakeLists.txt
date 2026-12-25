cmake_minimum_required(VERSION 3.22)

project(lexweir
  VERSION 0.1.0
  DESCRIPTION "C++20 AI Coding Security Firewall & Compliance Data-Plane"
  LANGUAGES C CXX
)

# ------------------------------------------------------------------------------
# Global C++20 & Tooling Discipline
# ------------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(LEXWEIR_BUILD_TESTS       "Build unit and architecture guard tests" ON)
option(LEXWEIR_GUARDS_ONLY       "Fast pre-commit mode: build only zero-dependency C++20 guard tests" OFF)
option(LEXWEIR_BUILD_FUZZ        "Build libFuzzer targets under tests/fuzz (requires Clang)" OFF)
option(LEXWEIR_ENABLE_ASAN_UBSAN "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(LEXWEIR_ENABLE_TSAN       "Enable ThreadSanitizer (mutually exclusive with ASan)" OFF)

if(LEXWEIR_ENABLE_ASAN_UBSAN AND LEXWEIR_ENABLE_TSAN)
  message(FATAL_ERROR "LEXWEIR_ENABLE_ASAN_UBSAN and LEXWEIR_ENABLE_TSAN cannot be enabled simultaneously.")
endif()

# ------------------------------------------------------------------------------
# Compiler Warnings & Sanitizer Interface Target
# ------------------------------------------------------------------------------
add_library(lexweir_build_flags INTERFACE)

if(MSVC)
  target_compile_options(lexweir_build_flags INTERFACE
    /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor /utf-8
  )
else()
  target_compile_options(lexweir_build_flags INTERFACE
    -Wall -Wextra -Wpedantic
    -Werror=return-type
    -Wshadow
    -Wnon-virtual-dtor
    -Wformat=2
    -Wno-unused-parameter
  )
endif()

if(LEXWEIR_ENABLE_ASAN_UBSAN)
  target_compile_options(lexweir_build_flags INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(lexweir_build_flags INTERFACE -fsanitize=address,undefined)
endif()

if(LEXWEIR_ENABLE_TSAN)
  target_compile_options(lexweir_build_flags INTERFACE -fsanitize=thread -fno-omit-frame-pointer)
  target_link_options(lexweir_build_flags INTERFACE -fsanitize=thread)
endif()

# Standalone Asio without Boost
target_compile_definitions(lexweir_build_flags INTERFACE
  ASIO_STANDALONE=1
  ASIO_NO_DEPRECATED=1
)

# ------------------------------------------------------------------------------
# Level 0: src/core (Zero third-party hard requirement in pure arena/wipe layer)
# Physical Dependency Level: L0 (Depends on nothing in src/)
# ------------------------------------------------------------------------------
add_library(lexweir_core STATIC
  src/core/arena.cpp
)
target_include_directories(lexweir_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(lexweir_core PUBLIC lexweir_build_flags)

# ------------------------------------------------------------------------------
# Fast Guard-Only Mode (Pre-commit / Instant CI before full vcpkg bootstrap)
# Usage: cmake -S . -B build-guards -DLEXWEIR_GUARDS_ONLY=ON && ctest --test-dir build-guards --output-on-failure
# ------------------------------------------------------------------------------
if(LEXWEIR_GUARDS_ONLY)
  enable_testing()

  add_executable(lexweir_arch_guard_test
    tests/guards/arch_guard_test.cpp
  )
  target_include_directories(lexweir_arch_guard_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/guards"
  )
  target_compile_definitions(lexweir_arch_guard_test PRIVATE
    LEXWEIR_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  )
  target_link_libraries(lexweir_arch_guard_test PRIVATE lexweir_build_flags)

  add_test(
    NAME lexweir.guards.architecture
    COMMAND lexweir_arch_guard_test --repo-root "${CMAKE_CURRENT_SOURCE_DIR}"
  )

  add_executable(lexweir_arena_budget_guard_test
    tests/guards/arena_budget_guard_test.cpp
  )
  target_include_directories(lexweir_arena_budget_guard_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/guards"
  )
  target_link_libraries(lexweir_arena_budget_guard_test PRIVATE
    lexweir_core
    lexweir_build_flags
  )

  add_test(
    NAME lexweir.guards.arena_zero_heap
    COMMAND lexweir_arena_budget_guard_test
  )

  message(STATUS "LEXWEIR_GUARDS_ONLY=ON: Configured zero-dependency architecture and arena guard tests.")
  return()
endif()

# ------------------------------------------------------------------------------
# Third-Party Dependency Resolution (vcpkg manifest / CMake CONFIG / PkgConfig)
# ------------------------------------------------------------------------------
find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(asio CONFIG REQUIRED)
find_package(re2 CONFIG REQUIRED)
find_package(simdjson CONFIG REQUIRED)
find_package(yyjson CONFIG REQUIRED)
find_package(ryml CONFIG REQUIRED)

# llhttp exports either llhttp::llhttp_static or llhttp::llhttp across vcpkg releases
find_package(llhttp CONFIG REQUIRED)
add_library(lexweir_dep_llhttp INTERFACE)
if(TARGET llhttp::llhttp_static)
  target_link_libraries(lexweir_dep_llhttp INTERFACE llhttp::llhttp_static)
elseif(TARGET llhttp::llhttp)
  target_link_libraries(lexweir_dep_llhttp INTERFACE llhttp::llhttp)
else()
  message(FATAL_ERROR "llhttp package found, but neither llhttp::llhttp_static nor llhttp::llhttp target exists.")
endif()

# nghttp2 exports unofficial::nghttp2::nghttp2 in vcpkg, or via PkgConfig on system installs
find_package(unofficial-nghttp2 CONFIG QUIET)
add_library(lexweir_dep_nghttp2 INTERFACE)
if(TARGET unofficial::nghttp2::nghttp2)
  target_link_libraries(lexweir_dep_nghttp2 INTERFACE unofficial::nghttp2::nghttp2)
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(NGHTTP2 REQUIRED IMPORTED_TARGET libnghttp2)
  target_link_libraries(lexweir_dep_nghttp2 INTERFACE PkgConfig::NGHTTP2)
endif()

# tree-sitter exports unofficial::tree-sitter::tree-sitter or tree-sitter::tree-sitter
find_package(unofficial-tree-sitter CONFIG QUIET)
add_library(lexweir_dep_treesitter INTERFACE)
if(TARGET unofficial::tree-sitter::tree-sitter)
  target_link_libraries(lexweir_dep_treesitter INTERFACE unofficial::tree-sitter::tree-sitter)
else()
  find_package(tree-sitter CONFIG QUIET)
  if(TARGET tree-sitter::tree-sitter)
    target_link_libraries(lexweir_dep_treesitter INTERFACE tree-sitter::tree-sitter)
  else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(TREESITTER REQUIRED IMPORTED_TARGET tree-sitter)
    target_link_libraries(lexweir_dep_treesitter INTERFACE PkgConfig::TREESITTER)
  endif()
endif()

target_link_libraries(lexweir_core PUBLIC OpenSSL::Crypto)
target_compile_definitions(lexweir_core PUBLIC LEXWEIR_HAS_OPENSSL=1)

# ------------------------------------------------------------------------------
# John Lakos Acyclic Physical Target Graph
#
#   L0: lexweir_core
#   L1: lexweir_pipeline (pure I/O-free!)   |   L1: lexweir_policy (RCU config)
#   L2: lexweir_audit
#   L3: lexweir_net (Asio + llhttp + nghttp2 + TLS)
#   L4: lexweir (CLI binary: wrap / serve)
# ------------------------------------------------------------------------------

# Level 1A: Pure I/O-Free Algorithm Pipeline (NO Asio, NO sockets, NO policy, NO audit)
add_library(lexweir_pipeline STATIC
  src/pipeline/pipeline_types.cpp
)
target_link_libraries(lexweir_pipeline
  PUBLIC
    lexweir_core
  PRIVATE
    re2::re2
    simdjson::simdjson
    yyjson::yyjson
    lexweir_dep_treesitter
)

# Level 1B: Lock-Free RCU Policy Engine (NO net, NO pipeline)
add_library(lexweir_policy STATIC
  src/policy/policy_snapshot.cpp
)
target_link_libraries(lexweir_policy
  PUBLIC
    lexweir_core
  PRIVATE
    re2::re2
    ryml::ryml
)

# Level 2: Tamper-Evident HMAC Hash-Chained Audit Writer
add_library(lexweir_audit STATIC
  src/audit/audit_record.cpp
)
target_link_libraries(lexweir_audit
  PUBLIC
    lexweir_core
    OpenSSL::Crypto
)

# Level 3: Shared-Nothing Network Coroutine & 3-Tier Upstream Pool
add_library(lexweir_net STATIC
  src/net/upstream_tier.cpp
)
target_link_libraries(lexweir_net
  PUBLIC
    lexweir_core
    lexweir_pipeline
    lexweir_policy
    lexweir_audit
  PRIVATE
    asio::asio
    OpenSSL::SSL
    OpenSSL::Crypto
    lexweir_dep_llhttp
    lexweir_dep_nghttp2
    Threads::Threads
)

# Level 4: CLI Executable (`lexweir wrap` / `lexweir serve`)
add_executable(lexweir
  src/cli/main.cpp
)
target_link_libraries(lexweir PRIVATE
  lexweir_net
  lexweir_build_flags
)

# ------------------------------------------------------------------------------
# Verification & Architecture Guard Suites
# ------------------------------------------------------------------------------
if(LEXWEIR_BUILD_TESTS)
  enable_testing()
  find_package(GTest CONFIG REQUIRED)

  add_executable(lexweir_arch_guard_test
    tests/guards/arch_guard_test.cpp
  )
  target_include_directories(lexweir_arch_guard_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/guards"
  )
  target_compile_definitions(lexweir_arch_guard_test PRIVATE
    LEXWEIR_HAS_GTEST=1
    LEXWEIR_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  )
  target_link_libraries(lexweir_arch_guard_test PRIVATE
    GTest::gtest
    lexweir_build_flags
  )

  add_test(
    NAME lexweir.guards.architecture
    COMMAND lexweir_arch_guard_test --repo-root "${CMAKE_CURRENT_SOURCE_DIR}"
  )

  add_executable(lexweir_arena_budget_guard_test
    tests/guards/arena_budget_guard_test.cpp
  )
  target_include_directories(lexweir_arena_budget_guard_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/guards"
  )
  target_compile_definitions(lexweir_arena_budget_guard_test PRIVATE
    LEXWEIR_HAS_GTEST=1
  )
  target_link_libraries(lexweir_arena_budget_guard_test PRIVATE
    lexweir_core
    GTest::gtest
    lexweir_build_flags
  )

  add_test(
    NAME lexweir.guards.arena_zero_heap
    COMMAND lexweir_arena_budget_guard_test
  )
endif()
