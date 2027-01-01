find_package(OpenSSL QUIET PATHS /opt/homebrew/opt/openssl@3 /opt/homebrew/opt/openssl@4 /opt/homebrew /usr/local)
find_package(llhttp CONFIG QUIET PATHS /opt/homebrew /usr/local)
if(NOT llhttp_FOUND AND NOT TARGET llhttp::llhttp AND NOT TARGET llhttp::llhttp_static)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(_LEXW_LLHTTP QUIET IMPORTED_TARGET GLOBAL libllhttp)
    if(NOT _LEXW_LLHTTP_FOUND)
      pkg_check_modules(_LEXW_LLHTTP QUIET IMPORTED_TARGET GLOBAL llhttp)
    endif()
    if(_LEXW_LLHTTP_FOUND)
      add_library(llhttp::llhttp INTERFACE IMPORTED GLOBAL)
      target_link_libraries(llhttp::llhttp INTERFACE PkgConfig::_LEXW_LLHTTP)
      set(llhttp_FOUND TRUE)
    endif()
  endif()
endif()
if(NOT llhttp_FOUND AND NOT TARGET llhttp::llhttp AND NOT TARGET llhttp::llhttp_static)
  find_path(_LEXW_LLHTTP_INCLUDE_DIR NAMES llhttp.h PATHS /opt/homebrew/include /usr/local/include /usr/include)
  find_library(_LEXW_LLHTTP_LIBRARY NAMES llhttp PATHS /opt/homebrew/lib /usr/local/lib /usr/lib)
  if(_LEXW_LLHTTP_INCLUDE_DIR AND _LEXW_LLHTTP_LIBRARY)
    add_library(llhttp::llhttp UNKNOWN IMPORTED GLOBAL)
    set_target_properties(llhttp::llhttp PROPERTIES
      IMPORTED_LOCATION "${_LEXW_LLHTTP_LIBRARY}"
      INTERFACE_INCLUDE_DIRECTORIES "${_LEXW_LLHTTP_INCLUDE_DIR}"
    )
    set(llhttp_FOUND TRUE)
  endif()
endif()
if(TARGET llhttp::llhttp OR TARGET llhttp::llhttp_static)
  set(llhttp_FOUND TRUE)
endif()

find_package(simdjson CONFIG QUIET PATHS /opt/homebrew /usr/local)
if(TARGET simdjson::simdjson)
  set(simdjson_FOUND TRUE)
endif()
find_package(Threads REQUIRED)

if(OpenSSL_FOUND AND llhttp_FOUND)
  add_library(lexweir_net_streaming STATIC
    "${CMAKE_SOURCE_DIR}/src/net/http_message.cpp"
    "${CMAKE_SOURCE_DIR}/src/net/upstream_pool.cpp"
    "${CMAKE_SOURCE_DIR}/src/net/proxy_session.cpp"
  )
  target_link_libraries(lexweir_net_streaming
    PUBLIC
      lexweir_pipeline_contracts
      OpenSSL::SSL
      OpenSSL::Crypto
    PRIVATE
      Threads::Threads
  )
  if(TARGET llhttp::llhttp_static)
    target_link_libraries(lexweir_net_streaming PUBLIC llhttp::llhttp_static)
  elseif(TARGET llhttp::llhttp)
    target_link_libraries(lexweir_net_streaming PUBLIC llhttp::llhttp)
  endif()

  add_executable(lexweir_streaming_proxy_test
    streaming_proxy_test.cpp
  )
  target_include_directories(lexweir_streaming_proxy_test PRIVATE
    "${CMAKE_SOURCE_DIR}/src"
    "${CMAKE_SOURCE_DIR}/tests/guards"
  )
  target_link_libraries(lexweir_streaming_proxy_test PRIVATE
    lexweir_net_streaming
    Threads::Threads
    lexweir_build_flags
  )

  add_test(
    NAME lexweir.net.streaming_proxy_core
    COMMAND lexweir_streaming_proxy_test
  )

  if(simdjson_FOUND)
    add_library(lexweir_gateway_server STATIC
      "${CMAKE_SOURCE_DIR}/src/net/gateway_server.cpp"
    )
    target_link_libraries(lexweir_gateway_server
      PUBLIC
        lexweir_net_streaming
        lexweir_policy_router
        lexweir_protocol_bridge
        lexweir_secret_vault_pipeline
      PRIVATE
        simdjson::simdjson
        Threads::Threads
    )

    add_executable(lexweir_gateway_e2e_test
      gateway_e2e_test.cpp
    )
    target_include_directories(lexweir_gateway_e2e_test PRIVATE
      "${CMAKE_SOURCE_DIR}/src"
      "${CMAKE_SOURCE_DIR}/tests/guards"
    )
    target_link_libraries(lexweir_gateway_e2e_test PRIVATE
      lexweir_gateway_server
      simdjson::simdjson
      Threads::Threads
      lexweir_build_flags
    )

    add_test(
      NAME lexweir.net.gateway_zcode_gemini_web_e2e
      COMMAND lexweir_gateway_e2e_test
    )

    add_executable(lexweir_spsc_bridge_zero_heap_test
      spsc_bridge_zero_heap_test.cpp
    )
    target_include_directories(lexweir_spsc_bridge_zero_heap_test PRIVATE
      "${CMAKE_SOURCE_DIR}/src"
      "${CMAKE_SOURCE_DIR}/tests/guards"
    )
    target_link_libraries(lexweir_spsc_bridge_zero_heap_test PRIVATE
      lexweir_gateway_server
      simdjson::simdjson
      Threads::Threads
      lexweir_build_flags
    )

    add_test(
      NAME lexweir.net.spsc_bridge_zero_heap
      COMMAND lexweir_spsc_bridge_zero_heap_test
    )
  endif()
else()
  message(STATUS "OpenSSL or llhttp not found in guard-only environment; skipping lexweir.net tests.")
endif()
