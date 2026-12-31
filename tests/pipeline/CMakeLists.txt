find_package(simdjson CONFIG QUIET PATHS /opt/homebrew /usr/local)
if(NOT simdjson_FOUND AND NOT TARGET simdjson::simdjson)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(_LEXW_SIMDJSON QUIET IMPORTED_TARGET GLOBAL simdjson)
    if(_LEXW_SIMDJSON_FOUND)
      add_library(simdjson::simdjson INTERFACE IMPORTED GLOBAL)
      target_link_libraries(simdjson::simdjson INTERFACE PkgConfig::_LEXW_SIMDJSON)
      set(simdjson_FOUND TRUE)
    endif()
  endif()
endif()
if(NOT simdjson_FOUND AND NOT TARGET simdjson::simdjson)
  find_path(_LEXW_SIMDJSON_INCLUDE_DIR NAMES simdjson.h PATHS /opt/homebrew/include /usr/local/include /usr/include)
  find_library(_LEXW_SIMDJSON_LIBRARY NAMES simdjson PATHS /opt/homebrew/lib /usr/local/lib /usr/lib)
  if(_LEXW_SIMDJSON_INCLUDE_DIR AND _LEXW_SIMDJSON_LIBRARY)
    add_library(simdjson::simdjson UNKNOWN IMPORTED GLOBAL)
    set_target_properties(simdjson::simdjson PROPERTIES
      IMPORTED_LOCATION "${_LEXW_SIMDJSON_LIBRARY}"
      INTERFACE_INCLUDE_DIRECTORIES "${_LEXW_SIMDJSON_INCLUDE_DIR}"
    )
    set(simdjson_FOUND TRUE)
  endif()
endif()
if(TARGET simdjson::simdjson)
  set(simdjson_FOUND TRUE)
endif()

if(simdjson_FOUND)
  add_library(lexweir_protocol_bridge STATIC
    "${CMAKE_SOURCE_DIR}/src/pipeline/protocol_bridge.cpp"
    "${CMAKE_SOURCE_DIR}/src/pipeline/tool_prompt_shim.cpp"
  )
  target_link_libraries(lexweir_protocol_bridge
    PUBLIC
      lexweir_pipeline_contracts
    PRIVATE
      simdjson::simdjson
  )

  add_executable(lexweir_protocol_bridge_test
    protocol_bridge_test.cpp
  )
  target_include_directories(lexweir_protocol_bridge_test PRIVATE
    "${CMAKE_SOURCE_DIR}/src"
    "${CMAKE_SOURCE_DIR}/tests/guards"
  )
  target_link_libraries(lexweir_protocol_bridge_test PRIVATE
    lexweir_protocol_bridge
    simdjson::simdjson
    lexweir_build_flags
  )

  add_test(
    NAME lexweir.pipeline.protocol_bridge_fsm
    COMMAND lexweir_protocol_bridge_test
  )

  add_executable(lexweir_tool_prompt_shim_test
    tool_prompt_shim_test.cpp
  )
  target_include_directories(lexweir_tool_prompt_shim_test PRIVATE
    "${CMAKE_SOURCE_DIR}/src"
    "${CMAKE_SOURCE_DIR}/tests/guards"
  )
  target_link_libraries(lexweir_tool_prompt_shim_test PRIVATE
    lexweir_protocol_bridge
    simdjson::simdjson
    lexweir_build_flags
  )

  add_test(
    NAME lexweir.pipeline.web_tool_shim_fsm
    COMMAND lexweir_tool_prompt_shim_test
  )
else()
  message(STATUS "simdjson not found in guard-only environment; skipping pipeline simdjson tests.")
endif()

# Fail-closed Google RE2 resolution for L1A SecretVault, HoldBackRestorer,
# ContextSlimmer, and JsonInspector suites (Maintainer-authorized Stop-Line).
find_package(absl CONFIG QUIET PATHS /opt/homebrew /usr/local)
find_package(re2 CONFIG QUIET PATHS /opt/homebrew /usr/local)
if(NOT re2_FOUND AND NOT TARGET re2::re2)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(_LEXW_RE2 QUIET IMPORTED_TARGET GLOBAL re2)
    if(_LEXW_RE2_FOUND)
      add_library(re2::re2 INTERFACE IMPORTED GLOBAL)
      target_link_libraries(re2::re2 INTERFACE PkgConfig::_LEXW_RE2)
      set(re2_FOUND TRUE)
    endif()
  endif()
endif()
if(NOT re2_FOUND AND NOT TARGET re2::re2)
  find_path(_LEXW_RE2_INCLUDE_DIR NAMES re2/re2.h PATHS /opt/homebrew/include /usr/local/include /usr/include)
  find_library(_LEXW_RE2_LIBRARY NAMES re2 PATHS /opt/homebrew/lib /usr/local/lib /usr/lib /usr/lib/x86_64-linux-gnu /usr/lib/aarch64-linux-gnu)
  if(_LEXW_RE2_INCLUDE_DIR AND _LEXW_RE2_LIBRARY)
    add_library(re2::re2 UNKNOWN IMPORTED GLOBAL)
    set_target_properties(re2::re2 PROPERTIES
      IMPORTED_LOCATION "${_LEXW_RE2_LIBRARY}"
      INTERFACE_INCLUDE_DIRECTORIES "${_LEXW_RE2_INCLUDE_DIR}"
    )
    set(re2_FOUND TRUE)
  endif()
endif()
if(TARGET re2::re2)
  set(re2_FOUND TRUE)
endif()

if(NOT re2_FOUND OR NOT TARGET re2::re2)
  message(FATAL_ERROR
    "Google RE2 (re2::re2 / <re2/re2.h>) is required for L1A SecretVault & SSE restorer tests "
    "(fail-closed: install libre2-dev on Ubuntu or `brew install re2` on macOS).")
endif()

if(NOT simdjson_FOUND OR NOT TARGET simdjson::simdjson)
  message(FATAL_ERROR
    "simdjson (simdjson::simdjson) is required for L1A HoldBackRestorer tests "
    "(fail-closed: install libsimdjson-dev on Ubuntu or `brew install simdjson` on macOS).")
endif()

add_library(lexweir_secret_vault_pipeline STATIC
  "${CMAKE_SOURCE_DIR}/src/pipeline/secret_vault.cpp"
  "${CMAKE_SOURCE_DIR}/src/pipeline/sse_restorer.cpp"
  "${CMAKE_SOURCE_DIR}/src/pipeline/context_slimming.cpp"
  "${CMAKE_SOURCE_DIR}/src/pipeline/json_inspector.cpp"
)
target_link_libraries(lexweir_secret_vault_pipeline
  PUBLIC
    lexweir_pipeline_contracts
  PRIVATE
    re2::re2
    simdjson::simdjson
)

add_executable(lexweir_secret_vault_test
  secret_vault_test.cpp
)
target_include_directories(lexweir_secret_vault_test PRIVATE
  "${CMAKE_SOURCE_DIR}/src"
  "${CMAKE_SOURCE_DIR}/tests/guards"
)
target_link_libraries(lexweir_secret_vault_test PRIVATE
  lexweir_secret_vault_pipeline
  re2::re2
  simdjson::simdjson
  lexweir_build_flags
)
add_test(
  NAME lexweir.pipeline.secret_vault
  COMMAND lexweir_secret_vault_test
)

add_executable(lexweir_sse_restorer_test
  sse_restorer_test.cpp
)
target_include_directories(lexweir_sse_restorer_test PRIVATE
  "${CMAKE_SOURCE_DIR}/src"
  "${CMAKE_SOURCE_DIR}/tests/guards"
)
target_link_libraries(lexweir_sse_restorer_test PRIVATE
  lexweir_secret_vault_pipeline
  simdjson::simdjson
  lexweir_build_flags
)
add_test(
  NAME lexweir.pipeline.sse_restorer
  COMMAND lexweir_sse_restorer_test
)

add_executable(lexweir_context_slimming_test
  context_slimming_test.cpp
)
target_include_directories(lexweir_context_slimming_test PRIVATE
  "${CMAKE_SOURCE_DIR}/src"
  "${CMAKE_SOURCE_DIR}/tests/guards"
)
target_link_libraries(lexweir_context_slimming_test PRIVATE
  lexweir_secret_vault_pipeline
  simdjson::simdjson
  lexweir_build_flags
)
add_test(
  NAME lexweir.pipeline.context_slimming_and_cow
  COMMAND lexweir_context_slimming_test
)
