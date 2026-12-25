find_package(OpenSSL QUIET PATHS /opt/homebrew/opt/openssl@3 /opt/homebrew/opt/openssl@4 /opt/homebrew /usr/local)
find_package(llhttp CONFIG QUIET PATHS /opt/homebrew /usr/local)
find_package(simdjson CONFIG QUIET PATHS /opt/homebrew /usr/local)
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
  endif()
else()
  message(STATUS "OpenSSL or llhttp not found in guard-only environment; skipping lexweir.net tests.")
endif()
