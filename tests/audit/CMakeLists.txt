add_library(lexweir_audit_chain STATIC
  "${CMAKE_SOURCE_DIR}/src/audit/audit_record.cpp"
  "${CMAKE_SOURCE_DIR}/src/audit/audit_chain.cpp"
)
target_include_directories(lexweir_audit_chain PUBLIC
  "${CMAKE_SOURCE_DIR}/src"
)
target_link_libraries(lexweir_audit_chain PUBLIC
  lexweir_core
  lexweir_build_flags
)

add_executable(lexweir_audit_chain_test
  audit_chain_test.cpp
)
target_include_directories(lexweir_audit_chain_test PRIVATE
  "${CMAKE_SOURCE_DIR}/src"
  "${CMAKE_SOURCE_DIR}/tests/guards"
)
target_link_libraries(lexweir_audit_chain_test PRIVATE
  lexweir_audit_chain
  lexweir_build_flags
)

add_test(
  NAME lexweir.audit.hmac_hash_chain
  COMMAND lexweir_audit_chain_test
)
