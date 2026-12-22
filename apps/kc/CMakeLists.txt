# Build the user-facing `kc` command from its single entry point.
add_executable(kc main.cpp vault_commands.cpp)

target_link_libraries(
  kc
  PRIVATE
    CLI11::CLI11
    kc::compiler
    kc::extraction
    kc::import
    kc::models
    kc::review
    kc::search
    kc::status
    kc::storage
    kc::vault
    kc_project_options
)

# Embed development and installation migration locations in the executable.
# The installed location is stored relative to the bin directory (normally
# "../share/kc/migrations"), so `cmake --install --prefix DIR` works for any DIR.
file(
  RELATIVE_PATH KC_MIGRATIONS_FROM_BINDIR
  "/prefix/${CMAKE_INSTALL_BINDIR}"
  "/prefix/${CMAKE_INSTALL_DATADIR}/kc/migrations"
)
target_compile_definitions(
  kc
  PRIVATE
    KC_SOURCE_MIGRATIONS_DIR="${PROJECT_SOURCE_DIR}/migrations"
    KC_MIGRATIONS_FROM_BINDIR="${KC_MIGRATIONS_FROM_BINDIR}"
    KC_VERSION="${PROJECT_VERSION}"
)

install(TARGETS kc RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
