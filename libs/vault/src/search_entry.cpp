#include "kc/vault/search_entry.hpp"

#include "kc/domain/markdown.hpp"
#include "kc/vault/vault_writer.hpp"

#include <sqlite3.h>

#include <memory>
#include <utility>

namespace kc::vault {
namespace {

using StatementHandle = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

[[noreturn]] void fail(sqlite3* connection) {
  throw VaultError(VaultErrorKind::state_error,
                   "could not write the search entry: " + std::string(sqlite3_errmsg(connection)));
}

StatementHandle prepare(sqlite3* connection, const char* sql) {
  sqlite3_stmt* statement = nullptr;
  if (sqlite3_prepare_v2(connection, sql, -1, &statement, nullptr) != SQLITE_OK) {
    sqlite3_finalize(statement);
    fail(connection);
  }
  return {statement, &sqlite3_finalize};
}

void bind_text(sqlite3* connection, sqlite3_stmt* statement, const int index,
               const std::string_view value) {
  if (sqlite3_bind_text(statement, index, value.data(), static_cast<int>(value.size()),
                        SQLITE_TRANSIENT) != SQLITE_OK) {
    fail(connection);
  }
}

void run(sqlite3* connection, sqlite3_stmt* statement) {
  if (sqlite3_step(statement) != SQLITE_DONE) fail(connection);
}

}  // namespace

std::string join_search_aliases(const std::vector<std::string>& aliases) {
  std::string joined;
  for (const auto& alias : aliases) {
    if (!joined.empty()) joined.push_back('\n');
    joined += alias;
  }
  return joined;
}

SearchEntry make_search_entry(std::string title, std::string joined_aliases,
                              const std::string_view article_content) {
  return {std::move(title), std::move(joined_aliases), domain::searchable_text(article_content)};
}

void write_search_entry(storage::Database& database, const domain::ArticleId& article_id,
                        const SearchEntry& entry) {
  auto* connection = database.native_handle();
  const auto remove = prepare(connection, "DELETE FROM article_fts WHERE article_id = ?");
  bind_text(connection, remove.get(), 1, article_id.value);
  run(connection, remove.get());
  const auto insert = prepare(
      connection, "INSERT INTO article_fts(article_id, title, aliases, body) VALUES (?, ?, ?, ?)");
  bind_text(connection, insert.get(), 1, article_id.value);
  bind_text(connection, insert.get(), 2, entry.title);
  bind_text(connection, insert.get(), 3, entry.aliases);
  bind_text(connection, insert.get(), 4, entry.body);
  run(connection, insert.get());
}

}  // namespace kc::vault
