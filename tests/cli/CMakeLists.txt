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

if(OpenSSL_FOUND AND TARGET lexweir_audit_chain)
  add_library(lexweir_audit_writer STATIC
    "${CMAKE_SOURCE_DIR}/src/cli/audit_writer.cpp"
  )
  target_include_directories(lexweir_audit_writer PUBLIC
    "${CMAKE_SOURCE_DIR}/src"
  )
  target_link_libraries(lexweir_audit_writer PUBLIC
    lexweir_audit_chain
    lexweir_policy_router
    OpenSSL::Crypto
    Threads::Threads
    lexweir_build_flags
  )

  add_executable(lexweir_audit_cli_test
    audit_cli_test.cpp
  )
  target_include_directories(lexweir_audit_cli_test PRIVATE
    "${CMAKE_SOURCE_DIR}/src"
    "${CMAKE_SOURCE_DIR}/tests/guards"
  )
  target_link_libraries(lexweir_audit_cli_test PRIVATE
    lexweir_audit_writer
    OpenSSL::Crypto
    lexweir_build_flags
  )

  add_test(
    NAME lexweir.cli.audit_writer_and_verify
    COMMAND lexweir_audit_cli_test
  )
endif()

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
    lexweir_audit_writer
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

  if(LEXWEIR_ENABLE_CONTROL_PLANE)
    find_package(RocksDB CONFIG QUIET PATHS /opt/homebrew/opt/rocksdb /opt/homebrew /usr/local)
    set(_LEXW_ROCKSDB_TARGET "")
    if(TARGET RocksDB::rocksdb-shared)
      set(_LEXW_ROCKSDB_TARGET RocksDB::rocksdb-shared)
    elseif(TARGET RocksDB::rocksdb)
      set(_LEXW_ROCKSDB_TARGET RocksDB::rocksdb)
    else()
      find_package(PkgConfig QUIET)
      if(PkgConfig_FOUND)
        pkg_check_modules(_LEXW_ROCKSDB QUIET IMPORTED_TARGET GLOBAL rocksdb)
        if(_LEXW_ROCKSDB_FOUND)
          set(_LEXW_ROCKSDB_TARGET PkgConfig::_LEXW_ROCKSDB)
        endif()
      endif()
    endif()
    if(NOT _LEXW_ROCKSDB_TARGET)
      find_path(_LEXW_ROCKSDB_INCLUDE_DIR NAMES rocksdb/db.h PATHS /opt/homebrew/opt/rocksdb/include /opt/homebrew/include /usr/local/include /usr/include)
      find_library(_LEXW_ROCKSDB_LIBRARY NAMES rocksdb PATHS /opt/homebrew/opt/rocksdb/lib /opt/homebrew/lib /usr/local/lib /usr/lib /usr/lib/x86_64-linux-gnu /usr/lib/aarch64-linux-gnu)
      if(_LEXW_ROCKSDB_INCLUDE_DIR AND _LEXW_ROCKSDB_LIBRARY)
        add_library(lexweir_guard_rocksdb UNKNOWN IMPORTED)
        set_target_properties(lexweir_guard_rocksdb PROPERTIES
          IMPORTED_LOCATION "${_LEXW_ROCKSDB_LIBRARY}"
          INTERFACE_INCLUDE_DIRECTORIES "${_LEXW_ROCKSDB_INCLUDE_DIR}"
        )
        set(_LEXW_ROCKSDB_TARGET lexweir_guard_rocksdb)
      endif()
    endif()

    if(NOT _LEXW_ROCKSDB_TARGET)
      message(FATAL_ERROR "LEXWEIR_ENABLE_CONTROL_PLANE=ON was requested, but RocksDB headers/library were not found.")
    endif()

    add_library(lexweir_control_plane STATIC
      "${CMAKE_SOURCE_DIR}/src/cli/control_plane_store.cpp"
      "${CMAKE_SOURCE_DIR}/src/cli/agent_hosting.cpp"
      "${CMAKE_SOURCE_DIR}/src/cli/control_plane_ipc.cpp"
    )
    target_include_directories(lexweir_control_plane PUBLIC
      "${CMAKE_SOURCE_DIR}/src"
    )
    target_link_libraries(lexweir_control_plane PUBLIC
      lexweir_audit_writer
      lexweir_plugin_manager
      lexweir_gateway_server
      lexweir_policy_router
      ${_LEXW_ROCKSDB_TARGET}
      OpenSSL::Crypto
      simdjson::simdjson
      Threads::Threads
      lexweir_build_flags
    )

    target_compile_definitions(lexweir PRIVATE LEXWEIR_ENABLE_CONTROL_PLANE=1)
    target_link_libraries(lexweir PRIVATE lexweir_control_plane)

    add_executable(lexweird
      "${CMAKE_SOURCE_DIR}/src/cli/lexweird_main.cpp"
    )
    set_target_properties(lexweird PROPERTIES
      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    target_compile_definitions(lexweird PRIVATE LEXWEIR_BUILD_LEXWEIRD_MAIN=1)
    target_link_libraries(lexweird PRIVATE
      lexweir_control_plane
      lexweir_build_flags
    )

    add_test(
      NAME lexweir.cli.lexweird_version_smoke
      COMMAND "${CMAKE_BINARY_DIR}/lexweird" --version
    )

    add_executable(lexweir_control_plane_test
      control_plane_test.cpp
    )
    target_include_directories(lexweir_control_plane_test PRIVATE
      "${CMAKE_SOURCE_DIR}/src"
      "${CMAKE_SOURCE_DIR}/tests/guards"
    )
    target_link_libraries(lexweir_control_plane_test PRIVATE
      lexweir_control_plane
      lexweir_build_flags
    )

    add_test(
      NAME lexweir.cli.control_plane_rocksdb_uds_hosting
      COMMAND lexweir_control_plane_test
    )
  endif()
endif()
