find_package(OpenSSL QUIET PATHS /opt/homebrew/opt/openssl@3 /opt/homebrew/opt/openssl@4 /opt/homebrew /usr/local)
# Root CMakeLists.txt traverses L0 -> L4 (pipeline, net before cli), so GLOBAL imported targets
# created by tests/{pipeline,net}/CMakeLists.txt also satisfy llhttp/simdjson when CONFIG lookup misses.
find_package(llhttp CONFIG QUIET PATHS /opt/homebrew /usr/local)
if(TARGET llhttp::llhttp OR TARGET llhttp::llhttp_static)
  set(llhttp_FOUND TRUE)
endif()
find_package(simdjson CONFIG QUIET PATHS /opt/homebrew /usr/local)
if(TARGET simdjson::simdjson)
  set(simdjson_FOUND TRUE)
endif()
find_package(Threads REQUIRED)

add_library(lexweir_cli_wrap STATIC
  "${CMAKE_SOURCE_DIR}/src/cli/wrap_command.cpp"
)
target_link_libraries(lexweir_cli_wrap PUBLIC lexweir_policy_router)

add_executable(lexweir_wrap_command_test
  wrap_command_test.cpp
)
target_include_directories(lexweir_wrap_command_test PRIVATE
  "${CMAKE_SOURCE_DIR}/src"
  "${CMAKE_SOURCE_DIR}/tests/guards"
)
target_link_libraries(lexweir_wrap_command_test PRIVATE
  lexweir_cli_wrap
  lexweir_build_flags
)

add_test(
  NAME lexweir.cli.wrap_zero_invasion
  COMMAND lexweir_wrap_command_test
)

# Build managed plugin lifecycle library, test suite & production `lexweir` binary
# whenever OpenSSL + llhttp + simdjson are present!
if(OpenSSL_FOUND AND llhttp_FOUND AND simdjson_FOUND AND TARGET lexweir_gateway_server)
  add_library(lexweir_plugin_manager STATIC
    "${CMAKE_SOURCE_DIR}/src/cli/plugin_manager.cpp"
  )
  target_include_directories(lexweir_plugin_manager PUBLIC
    "${CMAKE_SOURCE_DIR}/src"
  )
  target_link_libraries(lexweir_plugin_manager PUBLIC
    lexweir_gateway_server
    lexweir_policy_router
    OpenSSL::Crypto
    simdjson::simdjson
    Threads::Threads
    lexweir_build_flags
  )

  add_executable(lexweir_plugin_manager_test
    plugin_manager_test.cpp
  )
  target_include_directories(lexweir_plugin_manager_test PRIVATE
    "${CMAKE_SOURCE_DIR}/src"
    "${CMAKE_SOURCE_DIR}/tests/guards"
  )
  target_link_libraries(lexweir_plugin_manager_test PRIVATE
    lexweir_plugin_manager
    lexweir_build_flags
  )

  add_test(
    NAME lexweir.cli.plugin_gemini_web_lifecycle
    COMMAND lexweir_plugin_manager_test
  )

  add_executable(lexweir
    "${CMAKE_SOURCE_DIR}/src/cli/main.cpp"
  )
  set_target_properties(lexweir PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
  )
  target_link_libraries(lexweir PRIVATE
    lexweir_plugin_manager
    lexweir_gateway_server
    lexweir_cli_wrap
    simdjson::simdjson
    Threads::Threads
    lexweir_build_flags
  )

  add_test(
    NAME lexweir.cli.binary_version_smoke
    COMMAND "${CMAKE_BINARY_DIR}/lexweir" --version
  )
endif()
