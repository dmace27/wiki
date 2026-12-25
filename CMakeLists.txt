cmake_minimum_required(VERSION 3.25)

# Set these before project() loads vcpkg: its target-creation wrappers capture
# the policies active when the toolchain is read. Apple ld can resolve static
# archives without repeating them, so newer CMake versions can deduplicate.
# Older CMake versions retain their compatible (but noisier) link ordering.
if(POLICY CMP0156)
  cmake_policy(SET CMP0156 NEW)
endif()
if(POLICY CMP0179)
  cmake_policy(SET CMP0179 NEW)
endif()

# Define the root project and require C++ as its implementation language.
project(
  knowledge_compiler
  VERSION 0.1.0
  DESCRIPTION "Local-first compiler for source-grounded Obsidian knowledge bases"
  LANGUAGES CXX
)

if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  enable_language(OBJCXX)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

include(CTest)
include(GNUInstallDirs)
include(ProjectOptions)

option(KC_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(KC_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

# The static libraries also become part of libkc_service, a shared library.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# An interface library carries common compiler settings without producing a
# library file of its own.
add_library(kc_project_options INTERFACE)
target_compile_features(kc_project_options INTERFACE cxx_std_23)
kc_enable_warnings(kc_project_options ${KC_WARNINGS_AS_ERRORS})
if(KC_ENABLE_SANITIZERS)
  kc_enable_sanitizers(kc_project_options)
endif()

find_package(Threads REQUIRED)
find_package(CLI11 CONFIG REQUIRED)
# Require the manifest's curl package instead of falling back to a system SDK.
# Its imported target also carries the correct static-library dependencies.
find_package(CURL CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(nlohmann_json_schema_validator CONFIG REQUIRED)
find_package(PNG REQUIRED)
find_package(utf8proc CONFIG REQUIRED)
find_package(yaml-cpp CONFIG REQUIRED)
# The pinned sqlite3 port probes ICU for every static build, even without its
# unicode feature. Our manifest uses FTS5 and JSON1 only; ICU is not a dependency.
set(CMAKE_DISABLE_FIND_PACKAGE_ICU ON)
find_package(unofficial-sqlite3 CONFIG REQUIRED)

# Build each layer after its third-party dependencies are available.
add_subdirectory(libs/domain)
add_subdirectory(libs/storage)
add_subdirectory(libs/import)
add_subdirectory(libs/extraction)
add_subdirectory(libs/models)
add_subdirectory(libs/updates)
add_subdirectory(libs/compiler)
add_subdirectory(libs/review)
add_subdirectory(libs/vault)
add_subdirectory(libs/search)
add_subdirectory(libs/status)
add_subdirectory(apps/kc)

# The Mac app's engine. It uses POSIX processes, locks, and dynamic loading.
if(UNIX)
  add_subdirectory(libs/service)
  add_subdirectory(apps/worker)
endif()

if(BUILD_TESTING)
  add_subdirectory(tests)
endif()

install(
  DIRECTORY migrations/
  DESTINATION "${CMAKE_INSTALL_DATADIR}/kc/migrations"
  FILES_MATCHING PATTERN "*.sql"
)
