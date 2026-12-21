# Exercise the real .gitignore and pre-commit hook in a throwaway repository.
if(NOT DEFINED GIT_EXE OR NOT DEFINED REPO_ROOT OR NOT DEFINED KC_TEST_ROOT)
  message(FATAL_ERROR "GIT_EXE, REPO_ROOT, and KC_TEST_ROOT are required")
endif()

file(REMOVE_RECURSE "${KC_TEST_ROOT}")
file(MAKE_DIRECTORY "${KC_TEST_ROOT}")

# Run Git in the throwaway repository and require success.
function(run_git)
  execute_process(
    COMMAND "${GIT_EXE}" -c user.name=Test -c user.email=test@example.invalid
            -c commit.gpgsign=false ${ARGN}
    WORKING_DIRECTORY "${KC_TEST_ROOT}"
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE output
  )
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "git ${ARGN} failed: ${output}")
  endif()
endfunction()

# Require the hook to refuse the staged file and name it, then unstage it.
function(expect_blocked path)
  execute_process(
    COMMAND "${GIT_EXE}" -c user.name=Test -c user.email=test@example.invalid
            -c commit.gpgsign=false commit -m blocked
    WORKING_DIRECTORY "${KC_TEST_ROOT}"
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE output
  )
  string(FIND "${output}" "  ${path}\n" position)
  if(status EQUAL 0 OR position EQUAL -1)
    message(FATAL_ERROR "commit of '${path}' was not blocked: ${output}")
  endif()
  run_git(reset -q)
endfunction()

run_git(init -q)
file(COPY "${REPO_ROOT}/.gitignore" "${REPO_ROOT}/.githooks" DESTINATION "${KC_TEST_ROOT}")

# Track one private PDF before enabling the hook, as this repository once did.
file(WRITE "${KC_TEST_ROOT}/tracked.pdf" "old notes")
run_git(add -f tracked.pdf)
run_git(commit -q -m legacy)
run_git(config core.hooksPath .githooks)

# Ordinary files and the public benchmark must still commit through `git add .`,
# while private files are silently left out.
file(WRITE "${KC_TEST_ROOT}/README.md" "public")
file(WRITE "${KC_TEST_ROOT}/libs/vault/src/code.cpp" "public")
file(WRITE "${KC_TEST_ROOT}/docs/formula_benchmarking/handwritten.pdf" "public")
set(private_files
  "My Notes.PDF" "docs/book.epub" "week.goodnotes" "private/typed notes.md"
  "page-14.txt" "nested/sources/import.md")
foreach(path IN LISTS private_files)
  file(WRITE "${KC_TEST_ROOT}/${path}" "private")
endforeach()
run_git(add .)
run_git(commit -q -m public)
execute_process(
  COMMAND "${GIT_EXE}" ls-files
  WORKING_DIRECTORY "${KC_TEST_ROOT}" OUTPUT_VARIABLE tracked
)
set(expected ".githooks/pre-commit\n.gitignore\nREADME.md\ndocs/formula_benchmarking/handwritten.pdf\nlibs/vault/src/code.cpp\ntracked.pdf\n")
if(NOT tracked STREQUAL expected)
  message(FATAL_ERROR "unexpected tracked files:\n${tracked}")
endif()

# Force-adding bypasses .gitignore, so the hook must catch every private file.
foreach(path IN LISTS private_files)
  run_git(add -f -- "${path}")
  expect_blocked("${path}")
endforeach()

# Ignore rules don't apply to tracked files, so a re-export must also be caught.
file(WRITE "${KC_TEST_ROOT}/tracked.pdf" "new notes")
run_git(add tracked.pdf)
expect_blocked("tracked.pdf")

# A nested project's custom vault has no ignore rule and relies on the hook.
file(MAKE_DIRECTORY "${KC_TEST_ROOT}/study/.knowledge-compiler")
file(WRITE "${KC_TEST_ROOT}/study/wiki/Bayes Rule.md" "private")
run_git(add study)
expect_blocked("study/wiki/Bayes Rule.md")

# Removing private files must never be blocked.
run_git(rm -q --cached tracked.pdf)
run_git(commit -q -m remove)
