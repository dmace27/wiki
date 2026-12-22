#pragma once

#include "kc/domain/types.hpp"
#include "kc/storage/database.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace kc::vault {

/// One article_fts row. Apply, restore, `kc vault reindex`, and `kc vault
/// check` all build rows through make_search_entry, so a row written by any of
/// them compares equal to what check expects for the same file. Migration 012
/// converts older raw-Markdown rows with the same domain::searchable_text.
struct SearchEntry {
  std::string title;
  /// Aliases joined with '\n', in frontmatter order.
  std::string aliases;
  /// domain::searchable_text of the whole file: no frontmatter, ownership
  /// markers, footnotes, link targets, or Markdown escapes.
  std::string body;

  friend bool operator==(const SearchEntry&, const SearchEntry&) = default;
};

[[nodiscard]] std::string join_search_aliases(const std::vector<std::string>& aliases);

[[nodiscard]] SearchEntry make_search_entry(std::string title, std::string joined_aliases,
                                            std::string_view article_content);

/// Replace the article's row. Call inside the caller's transaction.
void write_search_entry(storage::Database& database, const domain::ArticleId& article_id,
                        const SearchEntry& entry);

}  // namespace kc::vault
