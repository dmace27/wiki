#include "kc/storage/migration_runner.hpp"

#include "kc/domain/markdown.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <regex>
#include <set>
#include <stdexcept>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kc::storage {
namespace {

struct Migration {
  int version;
  std::filesystem::path path;
};

/// Read a complete SQL migration into memory for execution as one script.
std::string read_file(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw StorageError("could not read migration: " + path.string());
  }
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

/// Format the current time as the project's UTC RFC 3339 timestamp.
std::string utc_now() {
  const auto now = std::chrono::system_clock::now();
  const auto time = std::chrono::system_clock::to_time_t(now);
  std::tm utc{};
#if defined(_WIN32)
  gmtime_s(&utc, &time);
#else
  gmtime_r(&time, &utc);
#endif
  std::ostringstream output;
  output << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
  return output.str();
}

/// Find valid `NUMBER_name.sql` files, reject duplicate version numbers, and
/// return them sorted in installation order.
std::vector<Migration> discover(const std::filesystem::path& directory) {
  if (!std::filesystem::is_directory(directory)) {
    throw StorageError("migration directory does not exist: " + directory.string());
  }

  const std::regex filename_pattern(R"(^([0-9]+)_[A-Za-z0-9_-]+\.sql$)");
  std::vector<Migration> migrations;
  std::set<int> versions;
  for (const auto& entry : std::filesystem::directory_iterator(directory)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    std::smatch match;
    const auto filename = entry.path().filename().string();
    if (!std::regex_match(filename, match, filename_pattern)) {
      continue;
    }
    const auto version = std::stoi(match[1].str());
    if (!versions.insert(version).second) {
      throw StorageError("duplicate migration version: " + std::to_string(version));
    }
    migrations.push_back({version, entry.path()});
  }
  std::ranges::sort(migrations, {}, &Migration::version);
  return migrations;
}

/// Determine whether the first migration has created its bookkeeping table.
bool has_migration_table(Database& database) {
  return database.scalar_integer(
             "SELECT COUNT(*) FROM sqlite_master WHERE type = 'table' AND name = 'schema_migrations';") == 1;
}

/// Load the migration version numbers already recorded in the database.
std::set<int> applied_versions(Database& database) {
  std::set<int> versions;
  if (!has_migration_table(database)) {
    return versions;
  }

  sqlite3_stmt* statement = nullptr;
  constexpr auto sql = "SELECT version FROM schema_migrations ORDER BY version";
  if (sqlite3_prepare_v2(database.native_handle(), sql, -1, &statement, nullptr) != SQLITE_OK) {
    throw StorageError("failed to read applied migrations");
  }
  while (sqlite3_step(statement) == SQLITE_ROW) {
    versions.insert(sqlite3_column_int(statement, 0));
  }
  sqlite3_finalize(statement);
  return versions;
}

/// Insert a successful version and its application time into migration history.
void record_migration(Database& database, const int version) {
  sqlite3_stmt* statement = nullptr;
  constexpr auto sql = "INSERT INTO schema_migrations(version, applied_at) VALUES (?, ?)";
  if (sqlite3_prepare_v2(database.native_handle(), sql, -1, &statement, nullptr) != SQLITE_OK) {
    throw StorageError("failed to prepare migration record");
  }
  const auto timestamp = utc_now();
  sqlite3_bind_int(statement, 1, version);
  sqlite3_bind_text(statement, 2, timestamp.c_str(), -1, SQLITE_TRANSIENT);
  const auto status = sqlite3_step(statement);
  sqlite3_finalize(statement);
  if (status != SQLITE_DONE) {
    throw StorageError("failed to record applied migration " + std::to_string(version));
  }
}

/// SQL wrapper for domain::searchable_text, so a migration can convert stored
/// article bodies with exactly the conversion that apply and restore use.
/// Non-text values (NULL) pass through unchanged.
void searchable_text_function(sqlite3_context* context, int /*count*/, sqlite3_value** values) {
  if (sqlite3_value_type(values[0]) != SQLITE_TEXT) {
    sqlite3_result_value(context, values[0]);
    return;
  }
  const auto* bytes = reinterpret_cast<const char*>(sqlite3_value_text(values[0]));
  const std::string_view body(bytes, static_cast<std::size_t>(sqlite3_value_bytes(values[0])));
  try {
    const auto text = domain::searchable_text(body);
    sqlite3_result_text64(context, text.data(), text.size(), SQLITE_TRANSIENT, SQLITE_UTF8);
  } catch (const std::exception& error) {
    sqlite3_result_error(context, error.what(), -1);
  }
}

void register_migration_functions(Database& database) {
  if (sqlite3_create_function_v2(database.native_handle(), "kc_searchable_text", 1,
                                 SQLITE_UTF8 | SQLITE_DETERMINISTIC | SQLITE_DIRECTONLY,
                                 nullptr, searchable_text_function, nullptr, nullptr,
                                 nullptr) != SQLITE_OK) {
    throw StorageError("failed to register migration SQL functions");
  }
}

}  // namespace

MigrationRunner::MigrationRunner(Database& database, std::filesystem::path migration_directory)
    : database_(database), migration_directory_(std::move(migration_directory)) {}

MigrationResult MigrationRunner::apply_all() {
  // Foreign keys are connection-local. WAL improves reliability for future
  // readers while a writer updates project state.
  database_.execute("PRAGMA foreign_keys = ON;");
  database_.execute("PRAGMA journal_mode = WAL;");
  register_migration_functions(database_);

  const auto migrations = discover(migration_directory_);
  auto applied = applied_versions(database_);
  MigrationResult result;

  for (const auto& migration : migrations) {
    if (applied.contains(migration.version)) {
      continue;
    }

    // SQLite table reconstruction requires foreign keys disabled before the
    // transaction. Validate all references before publication and restore
    // enforcement on both success and failure.
    database_.execute("PRAGMA foreign_keys = OFF;");
    try {
      database_.execute("BEGIN IMMEDIATE;");
      // The schema change and its history row commit together. This prevents a
      // half-applied migration from being mistaken for a successful one.
      database_.execute(read_file(migration.path));
      if (database_.scalar_integer(
              "SELECT COUNT(*) FROM pragma_foreign_key_check;") != 0) {
        throw StorageError("migration would break foreign-key references");
      }
      record_migration(database_, migration.version);
      database_.execute("COMMIT;");
      database_.execute("PRAGMA foreign_keys = ON;");
      result.applied_versions.push_back(migration.version);
      applied.insert(migration.version);
    } catch (...) {
      try {
        database_.execute("ROLLBACK;");
      } catch (...) {
        // Preserve the original migration error; a rollback error is secondary.
      }
      database_.execute("PRAGMA foreign_keys = ON;");
      throw;
    }
  }
  return result;
}

}  // namespace kc::storage
