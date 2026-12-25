# The service library answers the Mac app's requests (apps/mac/ENGINE.md) by
# reusing the other libraries. It exists once as a static library, for the
# worker and tests, and once as the shared library the app loads.
add_library(kc_service_core STATIC
  src/article_methods.cpp
  src/concepts.cpp
  src/errors.cpp
  src/jobs.cpp
  src/note_methods.cpp
  src/ollama.cpp
  src/project.cpp
  src/project_methods.cpp
  src/service.cpp
  src/suggestions.cpp
)

add_library(kc::service ALIAS kc_service_core)

target_include_directories(
  kc_service_core
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_link_libraries(
  kc_service_core
  PUBLIC
    kc::domain
    kc::extraction
    kc::models
    nlohmann_json::nlohmann_json
  PRIVATE
    kc::compiler
    kc::import
    kc::review
    kc::search
    kc::status
    kc::storage
    kc::vault
    unofficial::sqlite3::sqlite3
    ${CMAKE_DL_LIBS}
    kc_project_options
)

# Used only outside an app bundle; see bundled_migrations().
target_compile_definitions(
  kc_service_core
  PRIVATE KC_SOURCE_MIGRATIONS_DIR="${PROJECT_SOURCE_DIR}/migrations"
)

add_library(kc_service SHARED src/c_api.cpp)
target_link_libraries(kc_service PRIVATE kc_service_core kc_project_options)
target_include_directories(kc_service PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)

# Export the two C functions and nothing from SQLite, curl, or the libraries,
# so they cannot clash with the copies macOS loads into the app.
if(APPLE)
  set(KC_SERVICE_EXPORTS "${CMAKE_CURRENT_SOURCE_DIR}/exports.txt")
  target_link_options(kc_service PRIVATE "LINKER:-exported_symbols_list,${KC_SERVICE_EXPORTS}" LINKER:-dead_strip)
else()
  set(KC_SERVICE_EXPORTS "${CMAKE_CURRENT_SOURCE_DIR}/exports.map")
  target_link_options(kc_service PRIVATE "LINKER:--version-script,${KC_SERVICE_EXPORTS}")
endif()
set_target_properties(kc_service PROPERTIES LINK_DEPENDS "${KC_SERVICE_EXPORTS}")
