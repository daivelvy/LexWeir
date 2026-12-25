find_package(OpenSSL QUIET PATHS /opt/homebrew/opt/openssl@3 /opt/homebrew/opt/openssl@4 /opt/homebrew /usr/local)
find_package(llhttp CONFIG QUIET PATHS /opt/homebrew /usr/local)
find_package(simdjson CONFIG QUIET PATHS /opt/homebrew /usr/local)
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

# Build the real production `lexweir` binary straight into ${CMAKE_BINARY_DIR}/lexweir
# whenever OpenSSL + llhttp + simdjson are present!
if(OpenSSL_FOUND AND llhttp_FOUND AND simdjson_FOUND AND TARGET lexweir_gateway_server)
  add_executable(lexweir
    "${CMAKE_SOURCE_DIR}/src/cli/main.cpp"
  )
  set_target_properties(lexweir PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
  )
  target_link_libraries(lexweir PRIVATE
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
