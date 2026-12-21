#pragma once

// Internal helpers shared by `kc status` and `kc doctor`.

#include "kc/domain/types.hpp"
#include "kc/status/project_status.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

struct sqlite3;
struct sqlite3_stmt;

namespace kc::storage {
class Database;
}

namespace kc::status::detail {

struct LoadedProject {
  std::filesystem::path root;
  domain::ProjectConfig config;

  /// Return the absolute path of the project's state database.
  [[nodiscard]] std::filesystem::path state_path() const { return root / config.paths.state; }
};

/// Read and validate `kc.json`, throwing StatusError(invalid_project) on failure.
[[nodiscard]] LoadedProject load_project(const std::filesystem::path& project_root);

/// Open the state database read-only and without recovery, so inspection
/// never changes state. Throws StatusError(invalid_project) if it is missing.
[[nodiscard]] storage::Database open_state_read_only(const LoadedProject& project);

/// Count interrupted vault journals and extraction runs still marked running.
[[nodiscard]] RecoveryWork inspect_recovery_work(const LoadedProject& project,
                                                 storage::Database& database);

/// Prepared statement that finalizes itself; failures throw StatusError(state_error).
class Statement {
 public:
  Statement(sqlite3* connection, std::string_view sql);
  ~Statement();
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;

  /// Bind UTF-8 text to a 1-based parameter.
  void bind_text(int index, std::string_view value);
  /// Advance to the next row; return false once no rows remain.
  [[nodiscard]] bool next();
  /// Read a text column of the current row; NULL reads as empty.
  [[nodiscard]] std::string text(int column) const;
  /// Read an integer column of the current row.
  [[nodiscard]] std::int64_t integer(int column) const;
  /// Report whether a column of the current row is NULL.
  [[nodiscard]] bool is_null(int column) const;

 private:
  sqlite3* connection_;
  sqlite3_stmt* statement_{nullptr};
};

}  // namespace kc::status::detail
