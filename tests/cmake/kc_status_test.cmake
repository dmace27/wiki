# Black-box test of `kc status`: the JSON envelope lists an imported source
# with its ID, and running outside a project fails with exit 2.
if(NOT DEFINED KC_EXE OR NOT DEFINED KC_TEST_ROOT)
  message(FATAL_ERROR "KC_EXE and KC_TEST_ROOT are required")
endif()

file(REMOVE_RECURSE "${KC_TEST_ROOT}")
file(MAKE_DIRECTORY "${KC_TEST_ROOT}/outside")
execute_process(COMMAND "${KC_EXE}" init --project "${KC_TEST_ROOT}/project" --quiet
                RESULT_VARIABLE init_status ERROR_VARIABLE init_error)
if(NOT init_status EQUAL 0)
  message(FATAL_ERROR "kc init failed (${init_status}): ${init_error}")
endif()
file(WRITE "${KC_TEST_ROOT}/notes.md" "# Notes\n\nA Markov chain has the Markov property.\n")
execute_process(COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}/project" --quiet import
                        "${KC_TEST_ROOT}/notes.md"
                RESULT_VARIABLE import_status ERROR_VARIABLE import_error)
if(NOT import_status EQUAL 0)
  message(FATAL_ERROR "kc import failed (${import_status}): ${import_error}")
endif()

execute_process(COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}/project" --json status
                RESULT_VARIABLE status_status OUTPUT_VARIABLE status_output
                ERROR_VARIABLE status_error)
if(NOT status_status EQUAL 0)
  message(FATAL_ERROR "kc status failed (${status_status}): ${status_error}")
endif()
string(JSON ok GET "${status_output}" ok)
string(JSON source_count LENGTH "${status_output}" result sources)
string(JSON source_id GET "${status_output}" result sources 0 source_id)
string(JSON extraction TYPE "${status_output}" result sources 0 extraction_status)
if(NOT ok OR NOT source_count EQUAL 1 OR NOT source_id MATCHES "^src_"
   OR NOT extraction STREQUAL "NULL")
  message(FATAL_ERROR "kc status JSON did not list the unextracted source: ${status_output}")
endif()

# Human output must name the source ID and the next command to run.
execute_process(COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}/project" status
                RESULT_VARIABLE human_status OUTPUT_VARIABLE human_output)
if(NOT human_status EQUAL 0 OR NOT human_output MATCHES "next: kc extract ${source_id}")
  message(FATAL_ERROR "kc status human output lacks the next step: ${human_output}")
endif()

execute_process(COMMAND "${KC_EXE}" --json status
                WORKING_DIRECTORY "${KC_TEST_ROOT}/outside"
                RESULT_VARIABLE outside_status OUTPUT_VARIABLE outside_output)
string(JSON outside_code GET "${outside_output}" error code)
if(NOT outside_status EQUAL 2 OR NOT outside_code STREQUAL "invalid_project")
  message(FATAL_ERROR "kc status outside a project should exit 2: ${outside_output}")
endif()
