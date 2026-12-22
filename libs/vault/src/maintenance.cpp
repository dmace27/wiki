#include "kc/vault/maintenance.hpp"

#include "kc/domain/json.hpp"
#include "kc/domain/path.hpp"
#include "kc/domain/text.hpp"
#include "kc/import/integrity.hpp"
#include "kc/import/sha256.hpp"
#include "kc/storage/concept_identity.hpp"
#include "kc/storage/database.hpp"
#include "kc/updates/article_updates.hpp"
#include "kc/vault/rendering.hpp"
#include "kc/vault/source_copies.hpp"

#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string_view>
#include <system_error>
#include <utility>

namespace kc::vault {
namespace {

/// RAII wrapper for this file's parameterized SQLite statements.
class Statement {
 public:
  Statement(sqlite3* connection, const std::string_view sql) : connection_(connection) {
    const auto query = std::string(sql);
    if (sqlite3_prepare_v2(connection_, query.c_str(), -1, &statement_, nullptr) != SQLITE_OK) {
      throw VaultError(VaultErrorKind::state_error,
                       "failed to prepare vault maintenance query: " +
                           std::string(sqlite3_errmsg(connection_)));
    }
  }
  ~Statement() { sqlite3_finalize(statement_); }
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;

  void bind_text(const int index, const std::string_view value) {
    if (value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        sqlite3_bind_text(statement_, index, value.data(), static_cast<int>(value.size()),
                          SQLITE_TRANSIENT) != SQLITE_OK) {
      throw VaultError(VaultErrorKind::state_error, "failed to bind vault maintenance query");
    }
  }

  [[nodiscard]] int step() {
    const auto status = sqlite3_step(statement_);
    if (status != SQLITE_ROW && status != SQLITE_DONE) {
      throw VaultError(VaultErrorKind::state_error,
                       "vault maintenance query failed: " + std::string(sqlite3_errmsg(connection_)));
    }
    return status;
  }

  [[nodiscard]] bool is_null(const int column) const {
    return sqlite3_column_type(statement_, column) == SQLITE_NULL;
  }

  [[nodiscard]] std::string text(const int column) const {
    const auto* value = sqlite3_column_text(statement_, column);
    return value == nullptr ? std::string{}
                            : std::string(reinterpret_cast<const char*>(value),
                                          static_cast<std::size_t>(sqlite3_column_bytes(statement_, column)));
  }

 private:
  sqlite3* connection_;
  sqlite3_stmt* statement_{nullptr};
};

domain::ProjectConfig read_config(const std::filesystem::path& root) {
  std::ifstream input(root / "kc.json");
  if (!input) {
    throw VaultError(VaultErrorKind::invalid_project, "no readable kc.json at project root");
  }
  try {
    nlohmann::json document;
    input >> document;
    const auto parsed = domain::parse_project_config(document);
    if (!parsed) {
      throw VaultError(VaultErrorKind::invalid_project,
                       "invalid project configuration: " +
                           (parsed.issues.empty() ? std::string("unknown validation error")
                                                  : parsed.issues.front().message));
    }
    domain::validate_project_paths(root, *parsed.value);
    return *parsed.value;
  } catch (const nlohmann::json::exception&) {
    throw VaultError(VaultErrorKind::invalid_project, "project configuration is not valid JSON");
  } catch (const std::invalid_argument& error) {
    throw VaultError(VaultErrorKind::invalid_project, error.what());
  }
}

std::optional<std::string> read_file(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return std::nullopt;
  std::string content{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
  if (input.bad()) return std::nullopt;
  return content;
}

/// The `article_id` in a file's YAML frontmatter, if it has a readable one.
/// Ordinary notes without frontmatter, or with broken YAML, return nothing.
std::optional<std::string> frontmatter_article_id(const std::string& content) {
  std::istringstream input(content);
  std::string line;
  const auto next_line = [&]() {
    if (!std::getline(input, line)) return false;
    if (line.ends_with('\r')) line.pop_back();
    return true;
  };
  if (!next_line() || line != "---") return std::nullopt;
  std::string yaml;
  while (next_line()) {
    if (line == "---") {
      try {
        const auto metadata = YAML::Load(yaml);
        if (metadata.IsMap() && metadata["article_id"] && metadata["article_id"].IsScalar()) {
          return metadata["article_id"].Scalar();
        }
      } catch (const YAML::Exception&) {
      }
      return std::nullopt;
    }
    yaml += line + "\n";
  }
  return std::nullopt;
}

bool is_markdown(const std::filesystem::path& path) {
  auto extension = path.extension().string();
  std::ranges::transform(extension, extension.begin(),
                         [](const unsigned char character) { return std::tolower(character); });
  return extension == ".md";
}

/// Project-relative paths of every Markdown file in the vault, by the
/// `article_id` in its frontmatter. Hidden folders such as `.obsidian` and
/// `.trash`, the source-copy folder, symlinks, and kc's temporary files are
/// skipped.
std::map<std::string, std::vector<std::filesystem::path>> scan_vault(
    const std::filesystem::path& root, const domain::ProjectConfig& config) {
  std::map<std::string, std::vector<std::filesystem::path>> found;
  const auto vault = root / config.paths.vault;
  const auto sources = vault / config.vault.source_directory;
  if (!std::filesystem::is_directory(vault)) return found;
  std::error_code error;
  std::filesystem::recursive_directory_iterator entries(
      vault, std::filesystem::directory_options::skip_permission_denied, error);
  for (; !error && entries != std::filesystem::recursive_directory_iterator(); entries.increment(error)) {
    const auto& entry = *entries;
    const auto name = entry.path().filename().string();
    if (entry.is_directory() && !entry.is_symlink() &&
        (name.starts_with('.') || entry.path() == sources)) {
      entries.disable_recursion_pending();
      continue;
    }
    if (entry.is_symlink() || !entry.is_regular_file() || !is_markdown(entry.path()) ||
        name.starts_with('.') || name.find(".tmp-") != std::string::npos ||
        name.find(".kc-") != std::string::npos) {
      continue;
    }
    const auto content = read_file(entry.path());
    if (!content) continue;
    if (const auto id = frontmatter_article_id(*content)) {
      found[*id].push_back(entry.path().lexically_relative(root));
    }
  }
  std::ranges::for_each(found, [](auto& item) { std::ranges::sort(item.second); });
  return found;
}

struct TrackedArticle {
  domain::ArticleId article_id;
  std::string title;
  std::filesystem::path vault_path;
  bool has_history{false};
  std::string managed_sha256;
  std::string content_sha256;
};

std::vector<TrackedArticle> tracked_articles(sqlite3* connection) {
  Statement rows(connection,
      "SELECT a.article_id, a.title, a.vault_path, r.apply_run_id, r.managed_sha256, "
      "r.new_content_sha256 FROM articles a "
      "LEFT JOIN apply_runs r ON r.apply_run_id = a.current_apply_run_id "
      "ORDER BY lower(a.title), a.article_id");
  std::vector<TrackedArticle> articles;
  while (rows.step() == SQLITE_ROW) {
    articles.push_back({.article_id = {rows.text(0)},
                        .title = rows.text(1),
                        .vault_path = domain::path_from_utf8(rows.text(2)),
                        .has_history = !rows.is_null(3),
                        .managed_sha256 = rows.text(4),
                        .content_sha256 = rows.text(5)});
  }
  return articles;
}

/// The copy names one source version may have in the vault.
struct SourceCopyNames {
  domain::Sha256 sha256;
  std::filesystem::path stored_path;
  std::filesystem::path legacy;
  std::filesystem::path readable;
};

constexpr std::string_view source_columns =
    "v.sha256, v.stored_path, v.original_filename, s.source_id, v.source_version_id, "
    "s.display_name, s.source_kind";

SourceCopyNames source_names(const Statement& row, const domain::VaultConfig& config) {
  const auto kind = row.text(6) == "pdf"        ? domain::SourceKind::pdf
                    : row.text(6) == "markdown" ? domain::SourceKind::markdown
                                                : domain::SourceKind::text;
  const auto extension = source_copy_extension(row.text(2), kind);
  return {.sha256 = row.text(0),
          .stored_path = domain::path_from_utf8(row.text(1)),
          .legacy = config.source_directory /
                    legacy_source_copy_name({row.text(3)}, {row.text(4)}, extension),
          .readable = config.source_directory /
                      readable_source_copy_name(row.text(5), row.text(0), extension)};
}

std::vector<SourceCopyNames> cited_sources(sqlite3* connection, const domain::VaultConfig& config,
                                           const domain::ArticleId& article_id) {
  Statement rows(connection,
      "SELECT DISTINCT " + std::string(source_columns) +
          " FROM article_citations c JOIN source_pages p ON p.page_id = c.page_id "
          "JOIN source_versions v ON v.source_version_id = p.source_version_id "
          "JOIN sources s ON s.source_id = v.source_id WHERE c.article_id = ? "
          "ORDER BY v.source_version_id");
  rows.bind_text(1, article_id.value);
  std::vector<SourceCopyNames> sources;
  while (rows.step() == SQLITE_ROW) sources.push_back(source_names(rows, config));
  return sources;
}

/// Whether `content` contains a Markdown link to this vault-relative copy.
bool links_to(const std::string& content, const std::filesystem::path& copy) {
  return content.find("](" + source_link_target(copy)) != std::string::npos;
}

std::string joined_aliases(const std::vector<std::string>& aliases) {
  std::string joined;
  for (const auto& alias : aliases) {
    if (!joined.empty()) joined.push_back('\n');
    joined += alias;
  }
  return joined;
}

std::string text_path(const std::filesystem::path& path) { return domain::path_to_utf8(path); }

/// Where an article's file is now, as a project-relative path.
struct Location {
  std::optional<std::filesystem::path> path;
  bool moved{false};
};

/// Find an article's file, reporting each problem found on the way.
Location locate(const std::filesystem::path& root, const domain::ProjectConfig& config,
                const TrackedArticle& article,
                const std::map<std::string, std::vector<std::filesystem::path>>& scanned,
                std::vector<VaultIssue>& issues) {
  const auto issue = [&](std::string code, IssueSeverity severity, std::filesystem::path path,
                         std::string message, std::string fix) {
    issues.push_back({std::move(code), severity, article.article_id, article.title,
                      std::move(path), std::move(message), std::move(fix)});
  };
  const auto recorded = root / article.vault_path;
  std::vector<std::filesystem::path> claims;
  if (const auto found = scanned.find(article.article_id.value); found != scanned.end()) {
    claims = found->second;
  }
  std::error_code error;
  const auto status = std::filesystem::symlink_status(recorded, error);
  if (!domain::is_within(root / config.paths.vault, recorded)) {
    issue("article_unsafe", IssueSeverity::error, article.vault_path,
          "the recorded article path is outside the vault", "");
    return {};
  }
  if (std::filesystem::is_symlink(status) ||
      (std::filesystem::exists(status) && !std::filesystem::is_regular_file(status))) {
    issue("article_unsafe", IssueSeverity::error, article.vault_path,
          "the article is a symlink or not a regular file, so kc will not read or update it",
          "replace it with the regular Markdown file");
    return {};
  }
  if (std::filesystem::exists(status)) {
    for (const auto& other : claims) {
      if (other == article.vault_path) continue;
      issue("article_duplicate", IssueSeverity::warning, other,
            "this file has the same article_id as " + text_path(article.vault_path) +
                "; kc only updates and indexes the recorded file",
            "delete the copy, or remove its article_id line if you want to keep it as your own note");
    }
    return {.path = article.vault_path};
  }
  if (claims.size() == 1U) {
    issue("article_moved", IssueSeverity::warning, claims.front(),
          "the article moved from " + text_path(article.vault_path) + "; kc cannot update it there",
          "run 'kc vault reindex' to record the new path");
    return {.path = claims.front(), .moved = true};
  }
  if (claims.empty()) {
    issue("article_missing", IssueSeverity::error, article.vault_path,
          "the article file is missing and no Markdown file in the vault has its article_id",
          "move it back, or find a revision with 'kc history " + article.article_id.value +
              "' and bring it back with 'kc restore'");
  } else {
    std::string list;
    for (const auto& claim : claims) list += (list.empty() ? "" : ", ") + text_path(claim);
    issue("article_missing", IssueSeverity::error, article.vault_path,
          "the article file is missing and several files have its article_id: " + list,
          "keep one of them, then run 'kc vault reindex'");
  }
  return {};
}

/// Check the compiler-owned frontmatter and managed section of an article.
std::optional<std::vector<std::string>> check_content(
    const domain::ProjectConfig& config, const TrackedArticle& article,
    const std::filesystem::path& path, const std::string& content, std::vector<VaultIssue>& issues) {
  const auto issue = [&](std::string code, std::string message, std::string fix) {
    issues.push_back({std::move(code), IssueSeverity::error, article.article_id, article.title, path,
                      std::move(message), std::move(fix)});
  };
  std::optional<std::vector<std::string>> aliases;
  try {
    aliases = article_aliases(content, article.article_id, article.title);
  } catch (const VaultError& error) {
    issue("frontmatter_changed", error.what(),
          "put kc_schema, article_id, and title back as kc wrote them, and keep aliases a list of "
          "strings (see docs/MARKDOWN_METADATA.md)");
  }
  if (!article.has_history) return aliases;
  try {
    const auto managed = updates::managed_region(content, config.vault.generated_section_id);
    const auto changed = article.managed_sha256.empty()
                             ? source_import::sha256_text(content) != article.content_sha256
                             : source_import::sha256_text(managed) != article.managed_sha256;
    if (changed) {
      issue("managed_section_changed",
            "text between the kc:managed markers differs from what kc last wrote, so kc will "
            "refuse to update this article",
            "move your own notes outside the markers, or bring back the last revision with "
            "'kc history " + article.article_id.value + "' and 'kc restore'");
    }
  } catch (const std::invalid_argument& error) {
    issue("managed_markers_changed", error.what(),
          "restore both kc:managed marker comments exactly as kc wrote them");
  }
  return aliases;
}

}  // namespace

std::string to_string(const IssueSeverity severity) {
  switch (severity) {
    case IssueSeverity::error: return "error";
    case IssueSeverity::warning: return "warning";
    case IssueSeverity::info: return "info";
  }
  return "error";
}

std::size_t VaultCheckReport::count(const IssueSeverity severity) const {
  return static_cast<std::size_t>(std::ranges::count(issues, severity, &VaultIssue::severity));
}

VaultMaintenance::VaultMaintenance(std::filesystem::path project_root)
    : project_root_(std::filesystem::absolute(std::move(project_root)).lexically_normal()),
      config_(read_config(project_root_)) {
  if (!std::filesystem::is_regular_file(project_root_ / config_.paths.state)) {
    throw VaultError(VaultErrorKind::invalid_project,
                     "project state database does not exist; run 'kc init' first");
  }
}

VaultCheckReport VaultMaintenance::check() const {
  try {
    storage::Database database(project_root_ / config_.paths.state, storage::OpenMode::read_only);
    auto* connection = database.native_handle();
    const auto vault_root = project_root_ / config_.paths.vault;
    const auto scanned = scan_vault(project_root_, config_);
    VaultCheckReport report;
    std::set<std::filesystem::path> linked;      // vault-relative copies some article links to
    std::map<std::filesystem::path, bool> verified;  // vault-relative copy -> bytes match
    std::set<std::string> tracked_ids;

    for (const auto& article : tracked_articles(connection)) {
      ++report.articles_checked;
      tracked_ids.insert(article.article_id.value);
      const auto location = locate(project_root_, config_, article, scanned, report.issues);
      if (!location.path) continue;
      const auto content = read_file(project_root_ / *location.path);
      if (!content || !domain::is_valid_source_text(*content)) {
        report.issues.push_back({"article_unreadable", IssueSeverity::error, article.article_id,
                                 article.title, *location.path,
                                 "the article cannot be read as UTF-8 text", ""});
        continue;
      }
      const auto aliases = check_content(config_, article, *location.path, *content, report.issues);

      Statement indexed(connection, "SELECT aliases, body FROM article_fts WHERE article_id = ?");
      indexed.bind_text(1, article.article_id.value);
      if (indexed.step() != SQLITE_ROW) {
        report.issues.push_back({"search_missing", IssueSeverity::warning, article.article_id,
                                 article.title, *location.path,
                                 "kc search cannot find this article", "run 'kc vault reindex'"});
      } else if (indexed.text(1) != *content || (aliases && indexed.text(0) != joined_aliases(*aliases))) {
        report.issues.push_back({"search_stale", IssueSeverity::warning, article.article_id,
                                 article.title, *location.path,
                                 "kc search still shows the article as kc last wrote it, not your edits",
                                 "run 'kc vault reindex'"});
      }

      for (const auto& source : cited_sources(connection, config_.vault, article.article_id)) {
        for (const auto& copy : {source.legacy, source.readable}) {
          if (!links_to(*content, copy)) continue;
          linked.insert(copy);
          if (verified.contains(copy)) continue;
          const auto absolute = vault_root / copy;
          const auto project_relative = config_.paths.vault / copy;
          std::error_code error;
          const auto status = std::filesystem::symlink_status(absolute, error);
          bool matches = false;
          if (!std::filesystem::exists(status)) {
            report.issues.push_back({"source_copy_missing", IssueSeverity::error, article.article_id,
                article.title, project_relative,
                "a footnote links to this source copy, but it is missing",
                "copy " + text_path(source.stored_path) + " to " + text_path(project_relative)});
          } else if (std::filesystem::is_symlink(status) || !std::filesystem::is_regular_file(status)) {
            report.issues.push_back({"source_copy_changed", IssueSeverity::error, article.article_id,
                article.title, project_relative,
                "the source copy is a symlink or not a regular file",
                "replace it with a copy of " + text_path(source.stored_path)});
          } else if (source_import::sha256_file(absolute) != source.sha256) {
            report.issues.push_back({"source_copy_changed", IssueSeverity::error, article.article_id,
                article.title, project_relative,
                "the source copy's bytes differ from the imported source",
                "copy " + text_path(source.stored_path) + " over it"});
          } else {
            matches = true;
          }
          verified.emplace(copy, matches);
        }
      }
    }

    for (const auto& [id, paths] : scanned) {
      if (tracked_ids.contains(id)) continue;
      for (const auto& path : paths) {
        report.issues.push_back({"article_untracked", IssueSeverity::info, std::nullopt, "", path,
                                 "this file has kc frontmatter (article_id " + id +
                                     "), but kc does not track that article",
                                 ""});
      }
    }

    report.source_copies.directory = config_.paths.vault / config_.vault.source_directory;
    const auto directory = vault_root / config_.vault.source_directory;
    if (std::filesystem::is_directory(directory) && !std::filesystem::is_symlink(directory)) {
      std::error_code error;
      for (std::filesystem::recursive_directory_iterator entries(directory, error);
           !error && entries != std::filesystem::recursive_directory_iterator(); entries.increment(error)) {
        if (entries->is_symlink() || !entries->is_regular_file()) continue;
        ++report.source_copies.files;
        report.source_copies.bytes += entries->file_size();
        const auto relative = entries->path().lexically_relative(vault_root);
        if (!linked.contains(relative)) {
          report.source_copies.unlinked.push_back(config_.paths.vault / relative);
        }
      }
      std::ranges::sort(report.source_copies.unlinked);
    }
    return report;
  } catch (const storage::StorageError& error) {
    throw VaultError(VaultErrorKind::state_error,
                     "could not read project state: " + std::string(error.what()));
  }
}

ReindexResult VaultMaintenance::reindex() {
  try {
    storage::Database database(project_root_ / config_.paths.state);
    auto* connection = database.native_handle();
    database.execute("BEGIN IMMEDIATE;");
    struct Rollback {
      storage::Database& database;
      bool committed{false};
      ~Rollback() {
        if (committed) return;
        try {
          database.execute("ROLLBACK;");
        } catch (...) {
        }
      }
    } transaction{database};

    const auto scanned = scan_vault(project_root_, config_);
    const auto source_directory = project_root_ / config_.paths.vault / config_.vault.source_directory;
    ReindexResult result;
    for (const auto& article : tracked_articles(connection)) {
      std::vector<VaultIssue> found;
      const auto location = locate(project_root_, config_, article, scanned, found);
      const auto skip = [&](std::string code, std::string message, std::string fix) {
        result.skipped.push_back({std::move(code), IssueSeverity::error, article.article_id,
                                  article.title, location.path.value_or(article.vault_path),
                                  std::move(message), std::move(fix)});
      };
      if (!location.path) {
        // locate() explained why the file cannot be used.
        for (auto& issue : found) {
          if (issue.severity == IssueSeverity::error) result.skipped.push_back(std::move(issue));
        }
        continue;
      }
      if (location.moved) {
        const auto target = project_root_ / *location.path;
        if (!is_markdown(target) || domain::is_within(source_directory, target)) {
          skip("move_refused", "a tracked article must be a .md file outside the source-copy folder", "");
          continue;
        }
        try {
          storage::validate_concept_destination(connection, *location.path, article.article_id);
        } catch (const std::exception& error) {
          skip("move_refused", error.what(), "");
          continue;
        }
      }
      const auto content = read_file(project_root_ / *location.path);
      if (!content || !domain::is_valid_source_text(*content)) {
        skip("article_unreadable", "the article cannot be read as UTF-8 text", "");
        continue;
      }
      std::vector<std::string> aliases;
      try {
        aliases = article_aliases(*content, article.article_id, article.title);
      } catch (const VaultError& error) {
        skip("frontmatter_changed", error.what(),
             "put kc_schema, article_id, and title back as kc wrote them, then reindex again");
        continue;
      }
      if (location.moved) {
        Statement move(connection, "UPDATE articles SET vault_path = ? WHERE article_id = ?");
        move.bind_text(1, domain::path_to_utf8(*location.path));
        move.bind_text(2, article.article_id.value);
        static_cast<void>(move.step());
        result.moved.push_back({article.article_id, article.vault_path, *location.path});
      }
      Statement clear(connection, "DELETE FROM article_fts WHERE article_id = ?");
      clear.bind_text(1, article.article_id.value);
      static_cast<void>(clear.step());
      Statement insert(connection,
                       "INSERT INTO article_fts(article_id, title, aliases, body) VALUES (?, ?, ?, ?)");
      insert.bind_text(1, article.article_id.value);
      insert.bind_text(2, article.title);
      insert.bind_text(3, joined_aliases(aliases));
      insert.bind_text(4, *content);
      static_cast<void>(insert.step());
      ++result.reindexed;
    }
    database.execute("COMMIT;");
    transaction.committed = true;
    return result;
  } catch (const storage::StorageError& error) {
    throw VaultError(VaultErrorKind::state_error,
                     "could not update the search index: " + std::string(error.what()));
  }
}

}  // namespace kc::vault
