#include "project.hpp"

#include "errors.hpp"

#include "kc/domain/id.hpp"
#include "kc/domain/json.hpp"
#include "kc/domain/path.hpp"
#include "kc/storage/file_operation.hpp"

#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>

namespace kc::service {
namespace {

domain::SourceKind parse_kind(const std::string_view value) {
  if (value == "pdf") return domain::SourceKind::pdf;
  if (value == "markdown") return domain::SourceKind::markdown;
  return domain::SourceKind::text;
}

domain::TextStatus parse_status(const std::string_view value) {
  for (const auto status : {domain::TextStatus::native, domain::TextStatus::ocr_unreviewed,
                            domain::TextStatus::reviewed, domain::TextStatus::blank}) {
    if (domain::to_string(status) == value) return status;
  }
  return domain::TextStatus::failed;
}

/// Highest NNN in the shipped NNN_name.sql files.
std::int64_t latest_migration(const std::filesystem::path& directory) {
  std::int64_t latest = 0;
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
    if (entry.path().extension() != ".sql") continue;
    const auto name = entry.path().filename().string();
    std::int64_t version = 0;
    std::from_chars(name.data(), name.data() + name.size(), version);
    latest = std::max(latest, version);
  }
  if (latest == 0) {
    throw ServiceError(Code::internal, "The app is missing some of its files. Install it again.",
                       "no migrations in " + domain::path_to_utf8(directory));
  }
  return latest;
}

}  // namespace

storage::Database Project::read_state() const {
  return storage::Database(root / config.paths.state, storage::OpenMode::read_only, false);
}

Project load_project(const std::filesystem::path& folder) {
  const auto root = std::filesystem::absolute(folder).lexically_normal();
  std::ifstream input(root / "kc.json");
  if (!input) {
    // Only a genuinely absent settings file should offer first-time setup.
    std::error_code error;
    const auto status = std::filesystem::symlink_status(root / "kc.json", error);
    if (status.type() == std::filesystem::file_type::not_found) {
      throw ServiceError(Code::missing_project, "There's no project in this folder.",
                         domain::path_to_utf8(root));
    }
    throw ServiceError(Code::invalid_project, "Can't read kc.json. Check its permissions.",
                       "no readable kc.json in " + domain::path_to_utf8(root));
  }
  const auto unusable = [](const std::string& detail) {
    return ServiceError(Code::invalid_project,
                        "This project's settings can't be read. Fix kc.json, or open another folder.",
                        detail);
  };
  const auto document = nlohmann::json::parse(input, nullptr, false);
  if (document.is_discarded()) throw unusable("kc.json is not valid JSON");
  const auto parsed = domain::parse_project_config(document);
  if (!parsed) {
    throw unusable(parsed.issues.empty()
                       ? "invalid configuration"
                       : parsed.issues.front().path + ": " + parsed.issues.front().message);
  }
  try {
    domain::validate_project_paths(root, *parsed.value);
  } catch (const std::invalid_argument& error) {
    throw unusable(error.what());
  }
  return {.root = root, .config = *parsed.value};
}

void require_current_schema(const Project& project, const std::filesystem::path& migrations) {
  const auto setup = [](const std::string& detail) {
    return ServiceError(Code::needs_setup, "This project needs a quick update before it can open.", detail);
  };
  std::error_code error;
  if (!std::filesystem::is_regular_file(project.root / project.config.paths.state, error)) {
    throw setup("the state database does not exist");
  }
  const auto expected = latest_migration(migrations);
  auto database = project.read_state();
  if (database.scalar_integer("SELECT COUNT(*) FROM sqlite_master WHERE name = 'schema_migrations'") == 0) {
    throw setup("the state database has no schema");
  }
  const auto applied = database.scalar_integer("SELECT COALESCE(MAX(version), 0) FROM schema_migrations");
  if (applied < expected) {
    throw setup("schema " + std::to_string(applied) + " is older than " + std::to_string(expected));
  }
  if (applied > expected) {
    throw ServiceError(Code::invalid_project,
                       "This project was opened with a newer version of the app. Update the app to use it.",
                       "schema " + std::to_string(applied) + " is newer than " + std::to_string(expected));
  }
}

Statement::Statement(storage::Database& database, const std::string_view sql,
                     const std::vector<std::string>& parameters)
    : connection_(database.native_handle()) {
  const auto fail = [&] {
    const std::string message = sqlite3_errmsg(connection_);
    sqlite3_finalize(statement_);
    throw storage::StorageError("service query failed: " + message);
  };
  if (sqlite3_prepare_v2(connection_, sql.data(), static_cast<int>(sql.size()), &statement_, nullptr) !=
      SQLITE_OK) {
    fail();
  }
  int index = 0;
  for (const auto& value : parameters) {
    if (sqlite3_bind_text(statement_, ++index, value.data(), static_cast<int>(value.size()),
                          SQLITE_TRANSIENT) != SQLITE_OK) {
      fail();
    }
  }
}

Statement::~Statement() { sqlite3_finalize(statement_); }

bool Statement::next() {
  const auto status = sqlite3_step(statement_);
  if (status != SQLITE_ROW && status != SQLITE_DONE) {
    throw storage::StorageError("service query failed: " + std::string(sqlite3_errmsg(connection_)));
  }
  return status == SQLITE_ROW;
}

std::string Statement::text(const int column) const {
  const auto* value = sqlite3_column_text(statement_, column);
  if (value == nullptr) return {};
  return {reinterpret_cast<const char*>(value),
          static_cast<std::size_t>(sqlite3_column_bytes(statement_, column))};
}

std::int64_t Statement::integer(const int column) const { return sqlite3_column_int64(statement_, column); }

std::string note_name(const std::string& display_name) {
  constexpr std::array<std::string_view, 4> extensions{".pdf", ".md", ".markdown", ".txt"};
  const auto path = domain::path_from_utf8(display_name);
  auto extension = domain::path_to_utf8(path.extension());
  std::ranges::transform(extension, extension.begin(), [](const char character) {
    return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character;
  });
  if (std::ranges::find(extensions, extension) == extensions.end()) return display_name;
  return display_name.substr(0, display_name.size() - extension.size());
}

NoteVersion find_note(storage::Database& database, const std::string& note_id) {
  Statement row(database,
                "SELECT s.source_id, v.source_version_id, s.display_name, s.source_kind, s.handwritten "
                "FROM sources s JOIN source_versions v ON v.source_id = s.source_id "
                "WHERE s.source_id = ? AND s.archived_at IS NULL ORDER BY v.rowid DESC LIMIT 1",
                {note_id});
  if (!row.next()) throw ServiceError(Code::not_found, "These notes aren't in the project anymore.");
  return {.id = {row.text(0)},
          .version = {row.text(1)},
          .name = note_name(row.text(2)),
          .kind = parse_kind(row.text(3)),
          .handwritten = row.integer(4) != 0};
}

std::vector<StoredPage> read_pages(storage::Database& database, const domain::SourceVersionId& version,
                                   const std::optional<std::uint32_t> page_number) {
  Statement rows(database,
                 "SELECT page_id, page_number, text, text_sha256, text_status, image_path, require_review "
                 "FROM source_pages WHERE source_version_id = ? AND is_current = 1 " +
                     (page_number ? "AND page_number = " + std::to_string(*page_number) : std::string()) +
                     " ORDER BY page_number",
                 {version.value});
  std::vector<StoredPage> pages;
  while (rows.next()) {
    StoredPage page{.id = {rows.text(0)},
                    .number = static_cast<std::uint32_t>(rows.integer(1)),
                    .text = rows.text(2),
                    .text_sha256 = rows.text(3),
                    .status = parse_status(rows.text(4)),
                    .image_path = rows.text(5)};
    page.to_check = page.status != domain::TextStatus::failed && page.status != domain::TextStatus::blank &&
                    domain::needs_extraction_review(page.status, rows.integer(6) != 0);
    pages.push_back(std::move(page));
  }
  return pages;
}

void replace_file(const std::filesystem::path& path, const std::string_view content) {
  std::filesystem::create_directories(path.parent_path());
  auto temporary = path;
  temporary += ".tmp-" + domain::generate_prefixed_ulid("");
  try {
    storage::durable_write(temporary, content);
    std::error_code ignored;
    if (const auto old = std::filesystem::status(path, ignored); std::filesystem::exists(old)) {
      std::filesystem::permissions(temporary, old.permissions());
    }
    std::filesystem::rename(temporary, path);
  } catch (...) {
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    throw;
  }
}

}  // namespace kc::service
