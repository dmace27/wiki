#include "project_state.hpp"

#include "kc/domain/json.hpp"
#include "kc/domain/path.hpp"
#include "kc/storage/database.hpp"

#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>

namespace kc::status::detail {

LoadedProject load_project(const std::filesystem::path& project_root) {
  const auto root = std::filesystem::absolute(project_root).lexically_normal();
  std::ifstream input(root / "kc.json");
  if (!input) {
    throw StatusError(StatusErrorKind::invalid_project,
                      "no readable kc.json at " + domain::path_to_utf8(root) +
                          "; run 'kc init' first");
  }
  nlohmann::json document;
  try {
    input >> document;
  } catch (const nlohmann::json::exception& error) {
    throw StatusError(StatusErrorKind::invalid_project,
                      std::string("kc.json is not valid JSON: ") + error.what());
  }
  const auto parsed = domain::parse_project_config(document);
  if (!parsed) {
    const auto detail =
        parsed.issues.empty() ? std::string("unknown validation error")
                              : parsed.issues.front().path + ": " + parsed.issues.front().message;
    throw StatusError(StatusErrorKind::invalid_project,
                      "invalid project configuration: " + detail);
  }
  try {
    // Configured paths must stay inside the project before anything opens them.
    domain::validate_project_paths(root, *parsed.value);
  } catch (const std::invalid_argument& error) {
    throw StatusError(StatusErrorKind::invalid_project, error.what());
  }
  return {.root = root, .config = *parsed.value};
}

storage::Database open_state_read_only(const LoadedProject& project) {
  const auto path = project.state_path();
  if (!std::filesystem::is_regular_file(path)) {
    throw StatusError(StatusErrorKind::invalid_project,
                      "project state database does not exist; run 'kc init' first");
  }
  try {
    // reconcile_project=false: a status query must not trigger recovery.
    // Recovery is reported instead, so the user decides when it runs.
    return storage::Database(path, storage::OpenMode::read_only, false);
  } catch (const storage::StorageError& error) {
    throw StatusError(StatusErrorKind::state_error, error.what());
  }
}

RecoveryWork inspect_recovery_work(const LoadedProject& project,
                                   storage::Database& database) {
  RecoveryWork work;
  // The same journal names storage::recover_on_open reconciles.
  const auto journals = project.root / project.config.paths.cache / "transactions";
  std::error_code error;
  if (std::filesystem::is_directory(journals, error)) {
    for (const auto& entry : std::filesystem::directory_iterator(journals, error)) {
      const auto name = entry.path().filename().string();
      if (name.ends_with(".json") || name.ends_with(".json.pending")) {
        ++work.interrupted_operations;
      }
    }
  }
  try {
    work.running_extractions = static_cast<std::size_t>(database.scalar_integer(
        "SELECT COUNT(*) FROM extraction_runs WHERE status = 'running'"));
  } catch (const storage::StorageError& failure) {
    throw StatusError(StatusErrorKind::state_error, failure.what());
  }
  return work;
}

Statement::Statement(sqlite3* connection, const std::string_view sql)
    : connection_(connection) {
  const auto query = std::string(sql);
  if (sqlite3_prepare_v2(connection_, query.c_str(), -1, &statement_, nullptr) != SQLITE_OK) {
    throw StatusError(StatusErrorKind::state_error,
                      "failed to prepare status query: " +
                          std::string(sqlite3_errmsg(connection_)));
  }
}

Statement::~Statement() { sqlite3_finalize(statement_); }

void Statement::bind_text(const int index, const std::string_view value) {
  if (value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
      sqlite3_bind_text(statement_, index, value.data(), static_cast<int>(value.size()),
                        SQLITE_TRANSIENT) != SQLITE_OK) {
    throw StatusError(StatusErrorKind::state_error,
                      "failed to bind status query: " + std::string(sqlite3_errmsg(connection_)));
  }
}

bool Statement::next() {
  const auto status = sqlite3_step(statement_);
  if (status != SQLITE_ROW && status != SQLITE_DONE) {
    throw StatusError(StatusErrorKind::state_error,
                      "status query failed: " + std::string(sqlite3_errmsg(connection_)));
  }
  return status == SQLITE_ROW;
}

std::string Statement::text(const int column) const {
  const auto* value = sqlite3_column_text(statement_, column);
  return value == nullptr
             ? std::string{}
             : std::string(reinterpret_cast<const char*>(value),
                           static_cast<std::size_t>(sqlite3_column_bytes(statement_, column)));
}

std::int64_t Statement::integer(const int column) const {
  return sqlite3_column_int64(statement_, column);
}

bool Statement::is_null(const int column) const {
  return sqlite3_column_type(statement_, column) == SQLITE_NULL;
}

}  // namespace kc::status::detail
