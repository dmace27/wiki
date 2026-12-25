find_package(Catch2 3 CONFIG REQUIRED)
find_package(nlohmann_json_schema_validator CONFIG REQUIRED)

# Compile all Catch2 test cases into one test executable.
add_executable(kc_tests
  integration/bulk_concepts_tests.cpp
  integration/compiler_tests.cpp
  integration/end_to_end_tests.cpp
  integration/extraction_integrity_tests.cpp
  integration/extractor_tests.cpp
  integration/model_runner_tests.cpp
  integration/source_importer_tests.cpp
  integration/vault_writer_tests.cpp
  integration/migration_runner_tests.cpp
  integration/project_initializer_tests.cpp
  integration/review_service_tests.cpp
  integration/project_status_tests.cpp
  integration/search_index_tests.cpp
  unit/markdown_tests.cpp
  unit/rendered_diff_tests.cpp
  unit/concept_discovery_tests.cpp
  unit/concept_identity_tests.cpp
  unit/concept_links_tests.cpp
  unit/blank_page_tests.cpp
  unit/domain_json_tests.cpp
  unit/extraction_adapter_tests.cpp
  unit/id_tests.cpp
  unit/pdf_producer_tests.cpp
  unit/migration_location_tests.cpp
  unit/proposal_validator_tests.cpp
  unit/schema_fixture_tests.cpp
  unit/sha256_tests.cpp
  unit/source_copy_name_tests.cpp
  unit/suggestion_check_tests.cpp
)

target_link_libraries(
  kc_tests
  PRIVATE
    Catch2::Catch2WithMain
    kc::compiler
    kc::extraction
    kc::import
    kc::models
    kc::review
    kc::search
    kc::status
    kc::storage
    kc::vault
    kc::updates
    PNG::PNG
    yaml-cpp::yaml-cpp
    nlohmann_json_schema_validator::validator
    kc_project_options
)

target_compile_definitions(
  kc_tests
  PRIVATE
    KC_TEST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    KC_TEST_MIGRATIONS_DIR="${PROJECT_SOURCE_DIR}/migrations"
    KC_TEST_SCHEMAS_DIR="${PROJECT_SOURCE_DIR}/schemas"
)

# A tiny platform-neutral fixture helper lets the black-box CLI search test
# populate FTS5 state without requiring an external sqlite3 command.
add_executable(
  kc_search_fixture_seeder
  helpers/search_fixture_seeder.cpp
)
target_link_libraries(
  kc_search_fixture_seeder
  PRIVATE kc::storage kc_project_options
)

# Formula benchmark adapter for model suggestions. It needs a running Ollama
# server, so it is built on request and never run by CTest.
add_executable(
  formula_page_model EXCLUDE_FROM_ALL
  ${PROJECT_SOURCE_DIR}/docs/benchmarks/formula_page_model.cpp
)
target_link_libraries(
  formula_page_model
  PRIVATE kc::extraction kc::models kc_project_options
)

# Turn individual Catch2 TEST_CASE blocks into tests visible to CTest.
include(Catch)
catch_discover_tests(kc_tests)

# Exercise the actual CLI as a subprocess in addition to calling libraries.
add_test(
  NAME kc_cli_init
  COMMAND
    ${CMAKE_COMMAND}
      -DKC_EXE=$<TARGET_FILE:kc>
      -DKC_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/cli-init-project
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/kc_init_test.cmake
)

add_test(
  NAME kc_cli_import
  COMMAND
    ${CMAKE_COMMAND}
      -DKC_EXE=$<TARGET_FILE:kc>
      -DKC_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/cli-import-project
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/kc_import_test.cmake
)

add_test(
  NAME kc_cli_json_contract
  COMMAND
    ${CMAKE_COMMAND}
      -DKC_EXE=$<TARGET_FILE:kc>
      -DKC_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/cli-json-contract-project
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/kc_json_contract_test.cmake
)

add_test(
  NAME kc_cli_extract
  COMMAND
    ${CMAKE_COMMAND}
      -DKC_EXE=$<TARGET_FILE:kc>
      -DKC_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/cli-extract-project
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/kc_extract_test.cmake
)

add_test(
  NAME kc_cli_compile
  COMMAND
    ${CMAKE_COMMAND}
      -DKC_EXE=$<TARGET_FILE:kc>
      -DKC_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/cli-compile-project
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/kc_compile_test.cmake
)

add_test(
  NAME kc_cli_vault
  COMMAND
    ${CMAKE_COMMAND}
      -DKC_EXE=$<TARGET_FILE:kc>
      -DKC_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/cli-vault-project
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/kc_vault_test.cmake
)

add_test(
  NAME kc_cli_review
  COMMAND
    ${CMAKE_COMMAND}
      -DKC_EXE=$<TARGET_FILE:kc>
      -DKC_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/cli-review-project
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/kc_review_test.cmake
)

add_test(
  NAME kc_cli_status
  COMMAND
    ${CMAKE_COMMAND}
      -DKC_EXE=$<TARGET_FILE:kc>
      -DKC_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/cli-status-project
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/kc_status_test.cmake
)

add_test(
  NAME kc_cli_search
  COMMAND
    ${CMAKE_COMMAND}
      -DKC_EXE=$<TARGET_FILE:kc>
      -DKC_SEED_EXE=$<TARGET_FILE:kc_search_fixture_seeder>
      -DKC_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/cli-search-project
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/kc_search_test.cmake
)

# Install into a temporary prefix and run the installed binary as plain `kc`.
if(UNIX)
  add_test(
    NAME kc_cli_install
    COMMAND
      ${CMAKE_COMMAND}
        -DKC_BUILD_DIR=${PROJECT_BINARY_DIR}
        -DKC_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/cli-install
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/kc_install_test.cmake
  )
endif()

# The Mac app's engine, called as the app calls it.
if(UNIX)
  target_sources(kc_tests PRIVATE integration/service_tests.cpp)
  # The C functions are compiled in, so sanitizers cover them too.
  target_sources(kc_tests PRIVATE ${PROJECT_SOURCE_DIR}/libs/service/src/c_api.cpp)
  target_link_libraries(kc_tests PRIVATE kc::service)

  add_executable(kc_service_call_helper helpers/service_call.cpp)
  target_link_libraries(kc_service_call_helper PRIVATE kc_service kc_project_options)
endif()

# Check the repository's guard against committing personal notes and exports.
find_package(Git REQUIRED)
add_test(
  NAME private_files_guard
  COMMAND
    ${CMAKE_COMMAND}
      -DGIT_EXE=${GIT_EXECUTABLE}
      -DREPO_ROOT=${PROJECT_SOURCE_DIR}
      -DKC_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/private-files-guard
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/private_files_guard_test.cmake
)

# Bulk concepts through the real CLI, with a fake Ollama server in Python.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(
    NAME kc_cli_bulk_concepts
    COMMAND
      ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cli/bulk_concepts_smoke.py
        --kc $<TARGET_FILE:kc>
  )
  if(UNIX)
    add_test(
      NAME kc_worker_jobs
      COMMAND
        ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/worker/worker_smoke.py
          --worker $<TARGET_FILE:kc-worker>
          --service $<TARGET_FILE:kc_service_call_helper>
    )
  endif()
endif()
