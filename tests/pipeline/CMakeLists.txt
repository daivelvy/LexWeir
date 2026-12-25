find_package(simdjson CONFIG QUIET PATHS /opt/homebrew /usr/local)

if(simdjson_FOUND)
  add_library(lexweir_protocol_bridge STATIC
    "${CMAKE_SOURCE_DIR}/src/pipeline/protocol_bridge.cpp"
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
else()
  message(STATUS "simdjson not found in guard-only environment; skipping lexweir.pipeline.protocol_bridge_fsm.")
endif()
