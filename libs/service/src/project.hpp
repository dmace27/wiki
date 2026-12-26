#pragma once

#include "kc/domain/types.hpp"
#include "kc/storage/database.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3_stmt;

namespace kc::service {

/// An existing project whose settings were read and checked.
struct Project {
  std::filesystem::path root;
  domain::ProjectConfig config;

  [[nodiscard]] std::filesystem::path cache() const { return root / config.paths.cache; }
  [[nodiscard]] std::filesystem::path vault() const { return root / config.paths.vault; }
  /// Open the database without recovery, so looking never changes a project.
  [[nodiscard]] storage::Database read_state() const;
};

/// Throws `missing_project` for absent settings and `invalid_project` for unreadable settings.
[[nodiscard]] Project load_project(const std::filesystem::path& root);

/// Throws `needs_setup` for a database older than `migrations`, and
/// `invalid_project` for a newer one and `missing_project` for a missing one.
void require_current_schema(const Project& project, const std::filesystem::path& migrations);

/// Prepared statement that finalizes itself. Failures throw StorageError.
class Statement {
 public:
  Statement(storage::Database& database, std::string_view sql,
            const std::vector<std::string>& parameters = {});
  ~Statement();
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;

  [[nodiscard]] bool next();
  /// A NULL column reads as empty text.
  [[nodiscard]] std::string text(int column) const;
  [[nodiscard]] std::int64_t integer(int column) const;

 private:
  sqlite3* connection_;
  sqlite3_stmt* statement_{nullptr};
};

/// The newest version of one active note.
struct NoteVersion {
  domain::SourceId id;
  domain::SourceVersionId version;
  std::string name;
  domain::SourceKind kind{domain::SourceKind::text};
  bool handwritten{false};
};

/// Throws `not_found` when the note does not exist.
[[nodiscard]] NoteVersion find_note(storage::Database& database, const std::string& note_id);

/// A file name without the extension of a supported note, for display.
[[nodiscard]] std::string note_name(const std::string& display_name);

/// One current page of a note's newest version.
struct StoredPage {
  domain::PageId id;
  std::uint32_t number{1};
  std::string text;
  std::string text_sha256;
  domain::TextStatus status{domain::TextStatus::failed};
  /// Project-relative; empty for typed text files, which have no image.
  std::string image_path;
  bool to_check{false};

  /// Only a person can settle these.
  [[nodiscard]] bool needs_person() const { return to_check || status == domain::TextStatus::failed; }
};

/// Current pages in order. `page_number` limits the result to one page.
[[nodiscard]] std::vector<StoredPage> read_pages(storage::Database& database,
                                                 const domain::SourceVersionId& version,
                                                 std::optional<std::uint32_t> page_number = std::nullopt);

/// Replace a file in one step, so readers see the old or the new content.
void replace_file(const std::filesystem::path& path, std::string_view content);

}  // namespace kc::service
