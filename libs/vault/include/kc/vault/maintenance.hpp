#pragma once

#include "kc/domain/types.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace kc::vault {

/// How much a vault problem matters.
enum class IssueSeverity {
  /// kc cannot update this article, or a citation link is broken.
  error,
  /// kc state is out of date; `kc vault reindex` or a small fix repairs it.
  warning,
  /// Worth knowing, but nothing is wrong.
  info,
};

[[nodiscard]] std::string to_string(IssueSeverity severity);

/// One finding of `VaultMaintenance::check` or a reason `reindex` skipped an
/// article. `code` is a stable machine-readable name listed in
/// docs/VAULT_MAINTENANCE.md.
struct VaultIssue {
  std::string code;
  IssueSeverity severity{IssueSeverity::error};
  std::optional<domain::ArticleId> article_id;
  std::string title;
  /// Project-relative path of the file the issue is about, if any.
  std::filesystem::path path;
  std::string message;
  /// What the user can do about it, or empty.
  std::string fix;
};

/// Disk use of the vault's source-copy directory.
struct SourceCopyUsage {
  /// Project-relative directory, such as `vault/_sources`.
  std::filesystem::path directory;
  std::size_t files{0};
  std::uintmax_t bytes{0};
  /// Copies no current article links to. kc never deletes them, because
  /// restorable history snapshots may still link to them.
  std::vector<std::filesystem::path> unlinked;
};

struct VaultCheckReport {
  std::size_t articles_checked{0};
  std::vector<VaultIssue> issues;
  SourceCopyUsage source_copies;

  [[nodiscard]] std::size_t count(IssueSeverity severity) const;
  /// True when there are no errors. Warnings and info do not fail the check.
  [[nodiscard]] bool ok() const { return count(IssueSeverity::error) == 0U; }
};

/// An article whose file the user moved, and whose new path reindex recorded.
struct MovedArticle {
  domain::ArticleId article_id;
  std::filesystem::path from;
  std::filesystem::path to;
};

struct ReindexResult {
  std::size_t reindexed{0};
  std::vector<MovedArticle> moved;
  /// Articles whose search entry was left as it was, and why.
  std::vector<VaultIssue> skipped;
};

/// Checks and repairs the link between kc's state and articles that the user
/// edited or moved in Obsidian.
///
/// Neither operation writes Markdown or source files. `check` only reads.
/// `reindex` changes only the search index and, for an article moved inside
/// the vault, its recorded path, in one SQLite transaction. Opening the state
/// database first recovers interrupted applies, as every command does.
class VaultMaintenance {
 public:
  explicit VaultMaintenance(std::filesystem::path project_root);

  /// Report missing, moved, duplicated, or unsafe article files; changed
  /// compiler-owned frontmatter or managed sections; stale search entries;
  /// missing or changed source copies; and source-copy disk use.
  [[nodiscard]] VaultCheckReport check() const;

  /// Rebuild every article's search entry from its current file: the title kc
  /// tracks, the aliases in the file's frontmatter, and the whole file as the
  /// body. An article whose recorded file is missing, but whose `article_id`
  /// appears in exactly one Markdown file elsewhere in the vault, is recorded
  /// at that new path first.
  [[nodiscard]] ReindexResult reindex();

 private:
  std::filesystem::path project_root_;
  domain::ProjectConfig config_;
};

}  // namespace kc::vault
