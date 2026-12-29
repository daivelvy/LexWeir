cmake_minimum_required(VERSION 3.22)

project(lexweir
  VERSION 0.1.0
  DESCRIPTION "C++20 AI Coding Security Firewall & Multi-Agent Streaming Data-Plane"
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
option(LEXWEIR_GUARDS_ONLY       "Fast pre-commit/CI mode: build zero-dependency C++20 & doc guard tests" OFF)
option(LEXWEIR_ENABLE_CONTROL_PLANE "Build personal control plane (lexweird, RocksDB 4-CF, UDS IPC, Agent hosting)" OFF)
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

target_compile_definitions(lexweir_build_flags INTERFACE
  ASIO_STANDALONE=1
  ASIO_NO_DEPRECATED=1
)

# ------------------------------------------------------------------------------
# Level 0: src/core (Zero third-party hard requirement in pure arena/wipe layer)
# ------------------------------------------------------------------------------
add_library(lexweir_core STATIC
  src/core/arena.cpp
)
target_include_directories(lexweir_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(lexweir_core PUBLIC lexweir_build_flags)

# ------------------------------------------------------------------------------
# Fast Guard-Only Mode (Pre-commit / Parallel Worktree / Instant CI)
# ------------------------------------------------------------------------------
if(LEXWEIR_GUARDS_ONLY)
  enable_testing()

  # Compile all baseline L0-L3 contracts to guarantee cross-platform STL & ABI validity
  add_library(lexweir_pipeline_contracts STATIC
    src/pipeline/pipeline_types.cpp
    src/pipeline/pipeline_hook.cpp
    src/policy/policy_snapshot.cpp
    src/audit/audit_record.cpp
    src/net/upstream_tier.cpp
  )
  target_link_libraries(lexweir_pipeline_contracts PUBLIC lexweir_core)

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
    lexweir_pipeline_contracts
    lexweir_build_flags
  )

  add_test(
    NAME lexweir.guards.arena_zero_heap
    COMMAND lexweir_arena_budget_guard_test
  )

  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    add_test(
      NAME lexweir.guards.doc_contracts
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/guards/doc_contract_guard.py" "${CMAKE_CURRENT_SOURCE_DIR}"
    )
  endif()

  # Auto-discover modular per-layer test suites so parallel worktrees add tests
  # inside tests/<layer>/CMakeLists.txt with zero root CMakeLists.txt conflicts.
  foreach(_lexw_layer core pipeline policy audit net cli)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/${_lexw_layer}/CMakeLists.txt")
      add_subdirectory("tests/${_lexw_layer}")
    endif()
  endforeach()

  message(STATUS "LEXWEIR_GUARDS_ONLY=ON: Configured architecture, arena zero-heap, and doc lifecycle guard tests.")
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

find_package(llhttp CONFIG REQUIRED)
add_library(lexweir_dep_llhttp INTERFACE)
if(TARGET llhttp::llhttp_static)
  target_link_libraries(lexweir_dep_llhttp INTERFACE llhttp::llhttp_static)
elseif(TARGET llhttp::llhttp)
  target_link_libraries(lexweir_dep_llhttp INTERFACE llhttp::llhttp)
else()
  message(FATAL_ERROR "llhttp package found, but neither llhttp::llhttp_static nor llhttp::llhttp target exists.")
endif()

find_package(unofficial-nghttp2 CONFIG QUIET)
add_library(lexweir_dep_nghttp2 INTERFACE)
if(TARGET unofficial::nghttp2::nghttp2)
  target_link_libraries(lexweir_dep_nghttp2 INTERFACE unofficial::nghttp2::nghttp2)
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(NGHTTP2 REQUIRED IMPORTED_TARGET libnghttp2)
  target_link_libraries(lexweir_dep_nghttp2 INTERFACE PkgConfig::NGHTTP2)
endif()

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
# John Lakos Acyclic Physical Target Graph (L0 -> L1A/L1B -> L2 -> L3 -> L4)
# ------------------------------------------------------------------------------

# Level 1A: Pure I/O-Free Algorithm Pipeline
add_library(lexweir_pipeline STATIC
  src/pipeline/pipeline_types.cpp
  src/pipeline/pipeline_hook.cpp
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

# Level 1B: Lock-Free RCU Policy Engine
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

# Level 3: Shared-Nothing Network Coroutine & Upstream Pool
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

if(LEXWEIR_ENABLE_CONTROL_PLANE)
  find_package(RocksDB CONFIG QUIET PATHS /opt/homebrew/opt/rocksdb /opt/homebrew /usr/local)
  if(TARGET RocksDB::rocksdb-shared)
    set(_LEXW_ROCKSDB_TARGET RocksDB::rocksdb-shared)
  elseif(TARGET RocksDB::rocksdb)
    set(_LEXW_ROCKSDB_TARGET RocksDB::rocksdb)
  else()
    find_path(_LEXW_ROCKSDB_INCLUDE_DIR NAMES rocksdb/db.h PATHS /opt/homebrew/opt/rocksdb/include /opt/homebrew/include /usr/local/include /usr/include)
    find_library(_LEXW_ROCKSDB_LIBRARY NAMES rocksdb PATHS /opt/homebrew/opt/rocksdb/lib /opt/homebrew/lib /usr/local/lib /usr/lib /usr/lib/x86_64-linux-gnu /usr/lib/aarch64-linux-gnu)
    if(NOT _LEXW_ROCKSDB_INCLUDE_DIR OR NOT _LEXW_ROCKSDB_LIBRARY)
      message(FATAL_ERROR "LEXWEIR_ENABLE_CONTROL_PLANE=ON requires RocksDB headers and library.")
    endif()
    add_library(lexweir_dep_rocksdb UNKNOWN IMPORTED)
    set_target_properties(lexweir_dep_rocksdb PROPERTIES
      IMPORTED_LOCATION "${_LEXW_ROCKSDB_LIBRARY}"
      INTERFACE_INCLUDE_DIRECTORIES "${_LEXW_ROCKSDB_INCLUDE_DIR}"
    )
    set(_LEXW_ROCKSDB_TARGET lexweir_dep_rocksdb)
  endif()

  add_library(lexweir_control_plane STATIC
    src/cli/control_plane_store.cpp
    src/cli/agent_hosting.cpp
    src/cli/control_plane_ipc.cpp
  )
  target_link_libraries(lexweir_control_plane
    PUBLIC
      lexweir_net
      ${_LEXW_ROCKSDB_TARGET}
      OpenSSL::Crypto
      simdjson::simdjson
      Threads::Threads
      lexweir_build_flags
  )
  target_compile_definitions(lexweir PRIVATE LEXWEIR_ENABLE_CONTROL_PLANE=1)
  target_link_libraries(lexweir PRIVATE lexweir_control_plane)

  add_executable(lexweird
    src/cli/lexweird_main.cpp
  )
  target_compile_definitions(lexweird PRIVATE LEXWEIR_BUILD_LEXWEIRD_MAIN=1)
  target_link_libraries(lexweird PRIVATE
    lexweir_control_plane
    lexweir_build_flags
  )
endif()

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

  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    add_test(
      NAME lexweir.guards.doc_contracts
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/guards/doc_contract_guard.py" "${CMAKE_CURRENT_SOURCE_DIR}"
    )
  endif()
endif()
