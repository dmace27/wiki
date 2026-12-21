# Exercise extraction review and correction through the real terminal CLI.
if(NOT DEFINED KC_EXE OR NOT DEFINED KC_TEST_ROOT)
  message(FATAL_ERROR "KC_EXE and KC_TEST_ROOT are required")
endif()

file(REMOVE_RECURSE "${KC_TEST_ROOT}")
file(MAKE_DIRECTORY "${KC_TEST_ROOT}/work")
execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" init --quiet
  RESULT_VARIABLE init_status
  ERROR_VARIABLE init_error
)
if(NOT init_status EQUAL 0)
  message(FATAL_ERROR "kc init failed (${init_status}): ${init_error}")
endif()

set(source_file "${KC_TEST_ROOT}/work/probability.txt")
file(WRITE "${source_file}" "Markov chaim notes need review.\n")
execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" --json import "${source_file}"
  RESULT_VARIABLE import_status
  OUTPUT_VARIABLE import_output
  ERROR_VARIABLE import_error
)
if(NOT import_status EQUAL 0 OR
   NOT import_output MATCHES "\"source_id\":\"(src_[0-9A-HJKMNP-TV-Z]+)\"")
  message(FATAL_ERROR "kc import failed or omitted source ID: ${import_error} ${import_output}")
endif()
set(source_id "${CMAKE_MATCH_1}")

execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" extract "${source_id}" --quiet
  RESULT_VARIABLE extract_status
  ERROR_VARIABLE extract_error
)
if(NOT extract_status EQUAL 0)
  message(FATAL_ERROR "kc extract failed (${extract_status}): ${extract_error}")
endif()

execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" --json review extraction
          "${source_id}"
  RESULT_VARIABLE review_status
  OUTPUT_VARIABLE review_output
  ERROR_VARIABLE review_error
)
if(NOT review_status EQUAL 0)
  message(FATAL_ERROR "kc review extraction failed (${review_status}): ${review_error}")
endif()
if(NOT review_output MATCHES "\"image_path\":null" OR
   NOT review_output MATCHES "\"text_status\":\"native\"" OR
   NOT review_output MATCHES "Markov chaim notes need review")
  message(FATAL_ERROR "review output did not combine image, text, and status: ${review_output}")
endif()

execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" --json review extraction
          "${source_id}" --page 1 --text "Corrected Markov chain notes."
  RESULT_VARIABLE correction_status
  OUTPUT_VARIABLE correction_output
  ERROR_VARIABLE correction_error
)
if(NOT correction_status EQUAL 0)
  message(FATAL_ERROR "page correction failed (${correction_status}): ${correction_error}")
endif()
if(NOT correction_output MATCHES "Corrected Markov chain notes" OR
   NOT correction_output MATCHES "\"text_status\":\"reviewed\"" OR
   NOT correction_output MATCHES "\"corrected\":\\{")
  message(FATAL_ERROR "correction was not returned as reviewed: ${correction_output}")
endif()

# Export → edit → preview → submit. The preview must not change review state,
# and a submission bound to a stale draft hash must be refused.
set(draft_file "${KC_TEST_ROOT}/work/page-1-draft.txt")
execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" --json review extraction
          "${source_id}" --page 1 --draft-out "${draft_file}"
  RESULT_VARIABLE draft_status
  OUTPUT_VARIABLE draft_output
  ERROR_VARIABLE draft_error
)
if(NOT draft_status EQUAL 0 OR
   NOT draft_output MATCHES "\"text_sha256\":\"([0-9a-f]+)\"")
  message(FATAL_ERROR "draft export failed (${draft_status}): ${draft_error} ${draft_output}")
endif()
set(draft_sha256 "${CMAKE_MATCH_1}")
file(READ "${draft_file}" exported_draft)
if(NOT exported_draft STREQUAL "Corrected Markov chain notes.")
  message(FATAL_ERROR "draft export did not write exact page text: '${exported_draft}'")
endif()

execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" --json review extraction
          "${source_id}" --page 1 --draft-out "${draft_file}"
  RESULT_VARIABLE overwrite_status
  OUTPUT_VARIABLE overwrite_output
)
if(NOT overwrite_status EQUAL 2 OR NOT overwrite_output MATCHES "already exists")
  message(FATAL_ERROR "draft export overwrote an existing file: ${overwrite_output}")
endif()

execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" --json review extraction
          "${source_id}" --page 1 --preview
  RESULT_VARIABLE bare_preview_status
  OUTPUT_VARIABLE bare_preview_output
)
if(NOT bare_preview_status EQUAL 2)
  message(FATAL_ERROR "--preview without text was accepted: ${bare_preview_output}")
endif()

file(WRITE "${draft_file}" "Corrected Markov chain notes, P(X|Y).\n")
execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" --json review extraction
          "${source_id}" --page 1 --text-file "${draft_file}"
          --expect-text-sha256 "${draft_sha256}" --preview
  RESULT_VARIABLE preview_status
  OUTPUT_VARIABLE preview_output
  ERROR_VARIABLE preview_error
)
if(NOT preview_status EQUAL 0 OR
   NOT preview_output MATCHES "\"correction_preview\":\\{" OR
   NOT preview_output MATCHES "\\+Corrected Markov chain notes, P\\(X\\|Y\\)" OR
   NOT preview_output MATCHES "\"corrected\":null" OR
   NOT preview_output MATCHES "\"text\":\"Corrected Markov chain notes.\"")
  message(FATAL_ERROR "preview did not show a diff without submitting (${preview_status}): ${preview_error} ${preview_output}")
endif()

execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" --json review extraction
          "${source_id}" --page 1 --text-file "${draft_file}"
          --expect-text-sha256 "0000000000000000000000000000000000000000000000000000000000000000"
  RESULT_VARIABLE stale_status
  OUTPUT_VARIABLE stale_output
)
if(NOT stale_status EQUAL 3 OR NOT stale_output MATCHES "page changed during review")
  message(FATAL_ERROR "stale draft hash was not refused: ${stale_output}")
endif()

execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" --json review extraction
          "${source_id}" --page 1 --text-file "${draft_file}"
          --expect-text-sha256 "${draft_sha256}"
  RESULT_VARIABLE submit_status
  OUTPUT_VARIABLE submit_output
  ERROR_VARIABLE submit_error
)
if(NOT submit_status EQUAL 0 OR
   NOT submit_output MATCHES "P\\(X\\|Y\\)" OR
   NOT submit_output MATCHES "\"text_status\":\"reviewed\"" OR
   NOT submit_output MATCHES "\"corrected\":\\{")
  message(FATAL_ERROR "bound correction failed (${submit_status}): ${submit_error} ${submit_output}")
endif()

# Batch options reject single-page options, and a source with nothing pending
# exports successfully without creating a folder.
set(batch_folder "${KC_TEST_ROOT}/work/batch")
execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" --json review extraction
          "${source_id}" --export-dir "${batch_folder}"
  RESULT_VARIABLE batch_status
  OUTPUT_VARIABLE batch_output
)
if(NOT batch_status EQUAL 0 OR NOT batch_output MATCHES "\"pages\":\\[\\]" OR
   EXISTS "${batch_folder}")
  message(FATAL_ERROR "empty batch export used the wrong contract: ${batch_output}")
endif()
execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" --json review extraction
          "${source_id}" --submit-dir "${batch_folder}"
  RESULT_VARIABLE batch_status
  OUTPUT_VARIABLE batch_output
)
if(NOT batch_status EQUAL 2 OR NOT batch_output MATCHES "manifest.json")
  message(FATAL_ERROR "missing batch folder used the wrong contract: ${batch_output}")
endif()
execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" review extraction
          "${source_id}" --page 1 --export-dir "${batch_folder}"
  RESULT_VARIABLE batch_status
  OUTPUT_QUIET ERROR_QUIET
)
if(NOT batch_status EQUAL 2)
  message(FATAL_ERROR "--export-dir accepted --page")
endif()

set(missing_proposal "prp_01J00000000000000000000000")
execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" --json proposal show
          "${missing_proposal}"
  RESULT_VARIABLE show_status
  OUTPUT_VARIABLE show_output
)
if(NOT show_status EQUAL 3 OR
   NOT show_output MATCHES "\"code\":\"proposal_not_found\"")
  message(FATAL_ERROR "missing proposal show used the wrong contract: ${show_output}")
endif()

execute_process(
  COMMAND "${KC_EXE}" --project "${KC_TEST_ROOT}" --json proposal reject
          "${missing_proposal}" --reason "not ready"
  RESULT_VARIABLE reject_status
  OUTPUT_VARIABLE reject_output
)
if(NOT reject_status EQUAL 3 OR
   NOT reject_output MATCHES "\"code\":\"proposal_not_found\"")
  message(FATAL_ERROR "missing proposal reject used the wrong contract: ${reject_output}")
endif()
