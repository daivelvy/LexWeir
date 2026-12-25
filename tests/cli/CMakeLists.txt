add_library(lexweir_cli_wrap STATIC
  "${CMAKE_SOURCE_DIR}/src/policy/policy_snapshot.cpp"
  "${CMAKE_SOURCE_DIR}/src/policy/agent_router.cpp"
  "${CMAKE_SOURCE_DIR}/src/cli/wrap_command.cpp"
)
target_link_libraries(lexweir_cli_wrap PUBLIC lexweir_core)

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
