add_library(lexweir_policy_router STATIC
  "${CMAKE_SOURCE_DIR}/src/policy/policy_snapshot.cpp"
  "${CMAKE_SOURCE_DIR}/src/policy/agent_router.cpp"
  "${CMAKE_SOURCE_DIR}/src/policy/policy_loader.cpp"
)
target_link_libraries(lexweir_policy_router PUBLIC lexweir_core)

add_executable(lexweir_agent_router_test
  agent_router_test.cpp
)
target_include_directories(lexweir_agent_router_test PRIVATE
  "${CMAKE_SOURCE_DIR}/src"
  "${CMAKE_SOURCE_DIR}/tests/guards"
)
target_link_libraries(lexweir_agent_router_test PRIVATE
  lexweir_policy_router
  lexweir_build_flags
)

add_test(
  NAME lexweir.policy.agent_router_and_fences
  COMMAND lexweir_agent_router_test
)

add_executable(lexweir_policy_hot_reload_test
  policy_hot_reload_test.cpp
)
target_include_directories(lexweir_policy_hot_reload_test PRIVATE
  "${CMAKE_SOURCE_DIR}/src"
  "${CMAKE_SOURCE_DIR}/tests/guards"
)
target_link_libraries(lexweir_policy_hot_reload_test PRIVATE
  lexweir_policy_router
  lexweir_build_flags
)

add_test(
  NAME lexweir.policy.sighup_rcu_hot_reload
  COMMAND lexweir_policy_hot_reload_test
)

add_executable(lexweir_control_plane_protocol_test
  control_plane_protocol_test.cpp
)
target_include_directories(lexweir_control_plane_protocol_test PRIVATE
  "${CMAKE_SOURCE_DIR}/src"
  "${CMAKE_SOURCE_DIR}/tests/guards"
)
target_link_libraries(lexweir_control_plane_protocol_test PRIVATE
  lexweir_policy_router
  lexweir_build_flags
)

add_test(
  NAME lexweir.policy.control_plane_protocol
  COMMAND lexweir_control_plane_protocol_test
)
