# The status library answers "where am I in this project?" (`kc status`) and
# "can this machine run the pipeline?" (`kc doctor`). Both are read-only.
add_library(kc_status STATIC
  src/doctor.cpp
  src/project_state.cpp
  src/project_status.cpp
)

add_library(kc::status ALIAS kc_status)

target_include_directories(
  kc_status
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_link_libraries(
  kc_status
  PUBLIC
    kc::domain
    kc::extraction
    kc::models
  PRIVATE
    kc::review
    kc::storage
    nlohmann_json::nlohmann_json
    unofficial::sqlite3::sqlite3
    kc_project_options
)
