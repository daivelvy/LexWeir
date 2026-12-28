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
