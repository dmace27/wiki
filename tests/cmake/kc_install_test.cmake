# Black-box test of the supported install: `cmake --install` into a temporary
# prefix, then run the installed binary as plain `kc` through PATH and through
# a symlink, from an unrelated directory. A probe migration that exists only in
# the installed share/ directory proves kc used the installed migrations rather
# than falling back to the source tree.
if(NOT DEFINED KC_BUILD_DIR OR NOT DEFINED KC_TEST_ROOT)
  message(FATAL_ERROR "KC_BUILD_DIR and KC_TEST_ROOT are required")
endif()

file(REMOVE_RECURSE "${KC_TEST_ROOT}")
set(prefix "${KC_TEST_ROOT}/prefix")

execute_process(
  COMMAND "${CMAKE_COMMAND}" --install "${KC_BUILD_DIR}" --prefix "${prefix}"
  RESULT_VARIABLE install_status
  OUTPUT_VARIABLE install_output
  ERROR_VARIABLE install_error
)
if(NOT install_status EQUAL 0)
  message(FATAL_ERROR "cmake --install failed (${install_status}): ${install_error}")
endif()
if(NOT EXISTS "${prefix}/bin/kc")
  message(FATAL_ERROR "install did not create bin/kc:\n${install_output}")
endif()
file(GLOB installed_migrations "${prefix}/share/kc/migrations/*.sql")
if(NOT installed_migrations)
  message(FATAL_ERROR "install did not create share/kc/migrations/*.sql")
endif()

file(WRITE "${prefix}/share/kc/migrations/999_install_probe.sql"
     "CREATE TABLE install_probe (id INTEGER PRIMARY KEY);\n")

# A symlinked command (the other supported setup) must resolve the link.
file(MAKE_DIRECTORY "${KC_TEST_ROOT}/linkbin" "${KC_TEST_ROOT}/elsewhere")
file(CREATE_LINK "${prefix}/bin/kc" "${KC_TEST_ROOT}/linkbin/kc" SYMBOLIC)

# Run `kc ARGS` as a user would: a bare command name found through PATH.
function(run_bare_kc bindir expected_status out_var)
  list(JOIN ARGN " " arguments)
  execute_process(
    COMMAND /bin/sh -c "PATH='${bindir}':/usr/bin:/bin exec kc ${arguments}"
    WORKING_DIRECTORY "${KC_TEST_ROOT}/elsewhere"
    RESULT_VARIABLE status
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
  )
  if(NOT status EQUAL expected_status)
    message(FATAL_ERROR "kc ${arguments} via ${bindir} exited ${status}, expected ${expected_status}: ${output}${error}")
  endif()
  set(${out_var} "${output}" PARENT_SCOPE)
endfunction()

foreach(bindir IN ITEMS "${prefix}/bin" "${KC_TEST_ROOT}/linkbin")
  cmake_path(GET bindir FILENAME label)
  set(project "${KC_TEST_ROOT}/project-${label}")
  run_bare_kc("${bindir}" 0 init_output --json init --project "'${project}'")
  if(NOT init_output MATCHES "\"applied_migrations\":\\[[0-9,]*999\\]")
    message(FATAL_ERROR "kc via ${bindir} did not apply the installed migrations: ${init_output}")
  endif()
endforeach()

# --help and --version succeed; an unknown option is a usage error (exit 2).
run_bare_kc("${prefix}/bin" 0 help_output --help)
if(NOT help_output MATCHES "kc \\[OPTIONS\\] SUBCOMMAND")
  message(FATAL_ERROR "kc --help did not print usage: ${help_output}")
endif()
run_bare_kc("${prefix}/bin" 0 version_output --version)
if(NOT version_output MATCHES "kc [0-9]+\\.[0-9]+\\.[0-9]+")
  message(FATAL_ERROR "kc --version did not print a version: ${version_output}")
endif()
run_bare_kc("${prefix}/bin" 2 bogus_output --no-such-option)
