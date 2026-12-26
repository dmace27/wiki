#include "kc/vault/vault_writer.hpp"
#include "kc/vault/rendering.hpp"
#include "kc/vault/search_entry.hpp"
#include "kc/vault/preview.hpp"
#include "kc/vault/source_copies.hpp"
#include "kc/import/integrity.hpp"
#include "kc/updates/article_updates.hpp"

#include "kc/domain/id.hpp"
#include "kc/domain/concept.hpp"
#include "kc/domain/path.hpp"
#include "kc/domain/text.hpp"
#include "kc/domain/json.hpp"
#include "kc/domain/markdown.hpp"
#include "kc/import/sha256.hpp"
#include "kc/storage/database.hpp"
#include "kc/storage/file_operation.hpp"
#include "kc/storage/concept_identity.hpp"

#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <exception>
#include <iomanip>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace kc::vault {
namespace {

/// RAII wrapper for the vault layer's parameterized SQLite statements.
class Statement {
public:
  Statement(sqlite3 *connection, const std::string_view sql)
      : connection_(connection) {
    const auto query = std::string(sql);
    if (sqlite3_prepare_v2(connection_, query.c_str(), -1, &statement_,
                           nullptr) != SQLITE_OK) {
      throw VaultError(VaultErrorKind::state_error,
                       "failed to prepare vault state query: " +
                           std::string(sqlite3_errmsg(connection_)));
    }
  }

  ~Statement() { sqlite3_finalize(statement_); }
  Statement(const Statement &) = delete;
  Statement &operator=(const Statement &) = delete;

  void bind_text(const int index, const std::string_view value) {
    if (sqlite3_bind_text(statement_, index, value.data(),
                          static_cast<int>(value.size()),
                          SQLITE_TRANSIENT) != SQLITE_OK) {
      throw VaultError(VaultErrorKind::state_error,
                       "failed to bind vault state query: " +
                           std::string(sqlite3_errmsg(connection_)));
    }
  }

  void bind_integer(const int index, const std::int64_t value) {
    if (sqlite3_bind_int64(statement_, index, value) != SQLITE_OK) {
      throw VaultError(VaultErrorKind::state_error,
                       "failed to bind vault state query: " +
                           std::string(sqlite3_errmsg(connection_)));
    }
  }

  void bind_null(const int index) {
    if (sqlite3_bind_null(statement_, index) != SQLITE_OK) {
      throw VaultError(VaultErrorKind::state_error,
                       "failed to bind vault state query: " +
                           std::string(sqlite3_errmsg(connection_)));
    }
  }

  [[nodiscard]] int step() {
    const auto status = sqlite3_step(statement_);
    if (status != SQLITE_ROW && status != SQLITE_DONE) {
      throw VaultError(VaultErrorKind::state_error,
                       "vault state query failed: " +
                           std::string(sqlite3_errmsg(connection_)));
    }
    return status;
  }

  [[nodiscard]] std::string text(const int column) const {
    const auto *value = sqlite3_column_text(statement_, column);
    return value == nullptr
               ? std::string{}
               : std::string(reinterpret_cast<const char *>(value),
                             static_cast<std::size_t>(sqlite3_column_bytes(statement_, column)));
  }

  [[nodiscard]] std::int64_t integer(const int column) const {
    return sqlite3_column_int64(statement_, column);
  }

  [[nodiscard]] bool is_null(const int column) const {
    return sqlite3_column_type(statement_, column) == SQLITE_NULL;
  }

private:
  sqlite3 *connection_;
  sqlite3_stmt *statement_{nullptr};
};

/// Roll back database changes unless commit has completed.
class Transaction {
public:
  explicit Transaction(storage::Database &database) : database_(database) {
    database_.execute("BEGIN IMMEDIATE;");
  }

  ~Transaction() {
    if (!committed_) {
      try {
        database_.execute("ROLLBACK;");
      } catch (...) {
        // Preserve the primary application error.
      }
    }
  }

  Transaction(const Transaction &) = delete;
  Transaction &operator=(const Transaction &) = delete;

  void commit() {
    database_.execute("COMMIT;");
    committed_ = true;
  }

private:
  storage::Database &database_;
  bool committed_{false};
};

struct ArticleRecord {
  domain::ArticleId article_id;
  std::string title;
  std::string slug;
  std::filesystem::path vault_path;
};

struct ProposalRecord {
  domain::ProposalId proposal_id;
  std::optional<domain::ArticleId> article_id;
  domain::ProposalOperation operation{
      domain::ProposalOperation::create_article};
  std::string status;
  domain::ArticleProposal proposal;
};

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

bool is_safe_relative(const std::filesystem::path &path) {
  if (path.empty() || path.is_absolute()) {
    return false;
  }
  return std::ranges::none_of(
      path, [](const auto &component) { return component == ".."; });
}

using domain::is_within;

/// Resolve containment again for services reused after directories change.
std::filesystem::path checked_state_path(const std::filesystem::path& root,
                                         const domain::ProjectConfig& config) {
  try {
    domain::validate_project_paths(root, config);
  } catch (const std::invalid_argument& error) {
    throw VaultError(VaultErrorKind::invalid_project, error.what());
  }
  return root / config.paths.state;
}

domain::ProjectConfig read_config(const std::filesystem::path &root) {
  if (!domain::is_within(root, root / "kc.json")) {
    throw VaultError(VaultErrorKind::invalid_project, "configuration escapes project root");
  }
  std::ifstream input(root / "kc.json");
  if (!input) {
    throw VaultError(VaultErrorKind::invalid_project,
                     "no readable kc.json at project root");
  }

  try {
    nlohmann::json document;
    input >> document;
    const auto parsed = domain::parse_project_config(document);
    if (!parsed) {
      const auto detail = parsed.issues.empty() ? "unknown validation error"
                                                : parsed.issues.front().message;
      throw VaultError(VaultErrorKind::invalid_project,
                       "invalid project configuration: " + detail);
    }
    try {
      domain::validate_project_paths(root, *parsed.value);
    } catch (const std::invalid_argument& error) {
      throw VaultError(VaultErrorKind::invalid_project, error.what());
    }
    return *parsed.value;
  } catch (const nlohmann::json::exception &) {
    throw VaultError(VaultErrorKind::invalid_project,
                     "project configuration is not valid JSON");
  }
}

domain::ProposalOperation parse_operation(const std::string_view operation) {
  if (operation == "create_article") {
    return domain::ProposalOperation::create_article;
  }
  if (operation == "update_article") {
    return domain::ProposalOperation::update_article;
  }
  throw VaultError(VaultErrorKind::state_error,
                   "proposal has an unknown operation");
}

domain::SourceKind parse_source_kind(const std::string_view kind) {
  if (kind == "pdf") {
    return domain::SourceKind::pdf;
  }
  if (kind == "markdown") {
    return domain::SourceKind::markdown;
  }
  if (kind == "text") {
    return domain::SourceKind::text;
  }
  throw VaultError(VaultErrorKind::state_error,
                   "citation source has an unknown source kind");
}

ProposalRecord load_proposal(sqlite3 *connection,
                             const domain::ProposalId &proposal_id) {
  Statement statement(
      connection,
      "SELECT article_id, operation, payload_json, status FROM proposals "
      "WHERE proposal_id = ?");
  statement.bind_text(1, proposal_id.value);
  if (statement.step() != SQLITE_ROW) {
    throw VaultError(VaultErrorKind::proposal_not_found,
                     "proposal does not exist: " + proposal_id.value);
  }

  ProposalRecord record{.proposal_id = proposal_id,
                        .operation = parse_operation(statement.text(1)),
                        .status = statement.text(3)};
  if (!statement.is_null(0)) {
    record.article_id = domain::ArticleId{statement.text(0)};
  }

  try {
    const auto document = nlohmann::json::parse(statement.text(2));
    const auto parsed = domain::parse_article_proposal(document);
    if (!parsed) {
      const auto detail = parsed.issues.empty()
                              ? "unknown proposal validation error"
                              : parsed.issues.front().path + ": " +
                                    parsed.issues.front().message;
      throw VaultError(VaultErrorKind::validation_failed,
                       "stored proposal is invalid: " + detail);
    }
    record.proposal = *parsed.value;
  } catch (const nlohmann::json::exception &) {
    throw VaultError(VaultErrorKind::validation_failed,
                     "stored proposal payload is not valid JSON");
  }

  if (record.proposal.operation != record.operation) {
    throw VaultError(VaultErrorKind::validation_failed,
                     "proposal payload operation does not match state");
  }
  return record;
}

std::optional<ArticleRecord> load_article(sqlite3 *connection,
                                          const domain::ArticleId &article_id) {
  Statement statement(
      connection, "SELECT article_id, title, slug, vault_path FROM articles "
                  "WHERE article_id = ?");
  statement.bind_text(1, article_id.value);
  if (statement.step() != SQLITE_ROW) {
    return std::nullopt;
  }
  return ArticleRecord{.article_id = {statement.text(0)},
                       .title = statement.text(1),
                       .slug = statement.text(2),
                       .vault_path = domain::path_from_utf8(statement.text(3))};
}

/// Serialize a normalized citation row into an unambiguous set key.
std::string citation_key(const std::string_view section_key,
                         const std::size_t block_index,
                         const domain::Citation &citation) {
  std::string key;
  key.reserve(section_key.size() + citation.page_id.value.size() +
              citation.quote.size() + 64U);
  key += section_key;
  key.push_back('\0');
  key += std::to_string(block_index);
  key.push_back('\0');
  key += citation.page_id.value;
  key.push_back('\0');
  key += std::to_string(citation.start_char);
  key.push_back('\0');
  key += std::to_string(citation.end_char);
  key.push_back('\0');
  key += citation.quote;
  return key;
}

/// Load the citation rows of a proposal and the source copy each one links to.
/// `vault_root` decides between an existing legacy copy and a readable name.
CitationState load_citation_state(sqlite3 *connection,
                                  const ProposalRecord &proposal,
                                  const domain::ProjectConfig &config,
                                  const std::filesystem::path &vault_root) {
  Statement statement(
      connection,
      "SELECT pc.section_key, pc.block_index, pc.page_id, pc.start_char, "
      "pc.end_char, pc.quote, p.page_number, p.text, "
      "v.source_version_id, v.sha256, v.original_filename, v.stored_path, "
      "s.source_id, s.display_name, s.source_kind "
      "FROM proposal_citations pc "
      "JOIN source_pages p ON p.page_id = pc.page_id "
      "JOIN source_versions v ON v.source_version_id = p.source_version_id "
      "JOIN sources s ON s.source_id = v.source_id "
      "WHERE pc.proposal_id = ? "
      "ORDER BY pc.section_key, pc.block_index, pc.page_id, pc.start_char");
  statement.bind_text(1, proposal.proposal_id.value);

  CitationState state;
  while (statement.step() == SQLITE_ROW) {
    const auto start = static_cast<std::size_t>(statement.integer(3));
    const auto end = static_cast<std::size_t>(statement.integer(4));
    const auto page_text = statement.text(7);
    const auto quote = statement.text(5);
    if (start >= end || end > page_text.size() ||
        !domain::matches_stored_quote(std::string_view(page_text).substr(start, end - start), quote)) {
      throw VaultError(
          VaultErrorKind::validation_failed,
          "normalized proposal citation no longer matches its page");
    }

    const domain::Citation citation{.page_id = {statement.text(2)},
                                    .start_char = start,
                                    .end_char = end,
                                    .quote = quote};
    state.normalized_rows.insert(
        citation_key(statement.text(0),
                     static_cast<std::size_t>(statement.integer(1)), citation));

    SourceReference source{.page_id = citation.page_id,
                           .source_version_id = {statement.text(8)},
                           .source_id = {statement.text(12)},
                           .page_number =
                               static_cast<std::uint32_t>(statement.integer(6)),
                           .source_kind = parse_source_kind(statement.text(14)),
                           .display_name = statement.text(13),
                           .original_filename = statement.text(10),
                           .stored_path = statement.text(11),
                           .source_sha256 = statement.text(9)};
    if (!is_safe_relative(source.stored_path)) {
      throw VaultError(VaultErrorKind::state_error,
                       "citation source path is not project-relative");
    }
    const auto extension =
        source_copy_extension(source.original_filename, source.source_kind);
    source.vault_source_path = choose_source_copy_path(
        vault_root, config.vault,
        legacy_source_copy_name(source.source_id, source.source_version_id, extension),
        readable_source_copy_name(source.display_name, source.source_sha256, extension));

    const auto [found, inserted] =
        state.pages.emplace(source.page_id.value, std::move(source));
    if (!inserted &&
        (found->second.source_version_id.value != statement.text(8) ||
         found->second.page_number !=
             static_cast<std::uint32_t>(statement.integer(6)))) {
      throw VaultError(VaultErrorKind::state_error,
                       "citation page resolves to inconsistent source state");
    }
  }
  return state;
}

/// Ensure the immutable normalized rows still correspond exactly to citations
/// in the approved proposal payload.
void validate_normalized_citations(const ProposalRecord &proposal,
                                   const CitationState &state) {
  std::unordered_set<std::string> expected;
  std::unordered_map<std::string, std::size_t> next_block_index;
  for (const auto &section : proposal.proposal.sections) {
    const auto section_key = std::string(domain::to_string(section.key));
    for (const auto &block : section.blocks) {
      const auto block_index = next_block_index[section_key]++;
      for (const auto &citation : block.citations) {
        expected.insert(citation_key(section_key, block_index, citation));
      }
    }
  }
  for (const auto &related : proposal.proposal.related_concepts) {
    const auto block_index = next_block_index["related_concepts"]++;
    for (const auto &citation : related.citations) {
      expected.insert(citation_key("related_concepts", block_index, citation));
    }
  }

  if (expected.empty() || expected != state.normalized_rows) {
    throw VaultError(
        VaultErrorKind::validation_failed,
        "proposal citations do not match their normalized validated records");
  }
}

std::string read_file(const std::filesystem::path &path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw VaultError(VaultErrorKind::unsafe_write,
                     "could not read existing article: " + path.string());
  }
  std::string content{std::istreambuf_iterator<char>(input),
                      std::istreambuf_iterator<char>()};
  if (input.bad()) {
    throw VaultError(VaultErrorKind::unsafe_write,
                     "existing article could not be read completely");
  }
  return content;
}

void persist_success(storage::Database &database, const ProposalRecord &record,
                     const domain::ArticleId &article_id,
                     const std::filesystem::path &vault_path,
                     const domain::RunId &apply_run_id,
                     const std::optional<domain::Sha256> &previous_sha256,
                     const domain::Sha256 &new_sha256,
                     const std::optional<std::filesystem::path> &backup_path,
                     const std::string &rendered_content,
                     const std::vector<std::string>& effective_aliases,
                     const std::string_view section_id) {
  const auto timestamp = utc_now();

  if (record.operation == domain::ProposalOperation::create_article) {
    Statement insert(
        database.native_handle(),
        "INSERT INTO articles(article_id, title, slug, vault_path, "
        "content_sha256, created_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?)");
    insert.bind_text(1, article_id.value);
    insert.bind_text(2, record.proposal.article.title);
    insert.bind_text(3, record.proposal.article.slug);
    insert.bind_text(4, domain::path_to_utf8(vault_path));
    insert.bind_text(5, new_sha256);
    insert.bind_text(6, timestamp);
    insert.bind_text(7, timestamp);
    static_cast<void>(insert.step());
  } else {
    Statement update(database.native_handle(),
                     "UPDATE articles SET content_sha256 = ?, updated_at = ? "
                     "WHERE article_id = ?");
    update.bind_text(1, new_sha256);
    update.bind_text(2, timestamp);
    update.bind_text(3, article_id.value);
    static_cast<void>(update.step());
    if (sqlite3_changes(database.native_handle()) != 1) {
      throw VaultError(VaultErrorKind::state_error,
                       "article disappeared while applying proposal");
    }
  }

  Statement delete_citations(
      database.native_handle(),
      "DELETE FROM article_citations WHERE article_id = ?");
  delete_citations.bind_text(1, article_id.value);
  static_cast<void>(delete_citations.step());

  Statement insert_citations(
      database.native_handle(),
      "INSERT INTO article_citations(article_id, section_key, block_index, "
      "page_id) SELECT DISTINCT ?, section_key, block_index, page_id "
      "FROM proposal_citations WHERE proposal_id = ?");
  insert_citations.bind_text(1, article_id.value);
  insert_citations.bind_text(2, record.proposal_id.value);
  static_cast<void>(insert_citations.step());

  Statement audit(
      database.native_handle(),
      "INSERT INTO apply_runs(apply_run_id, proposal_id, article_id, "
      "previous_content_sha256, new_content_sha256, backup_path, applied_at) "
      "VALUES (?, ?, ?, ?, ?, ?, ?)");
  audit.bind_text(1, apply_run_id.value);
  audit.bind_text(2, record.proposal_id.value);
  audit.bind_text(3, article_id.value);
  if (previous_sha256) {
    audit.bind_text(4, *previous_sha256);
  } else {
    audit.bind_null(4);
  }
  audit.bind_text(5, new_sha256);
  if (backup_path) {
    audit.bind_text(6, backup_path->generic_string());
  } else {
    audit.bind_null(6);
  }
  audit.bind_text(7, timestamp);
  static_cast<void>(audit.step());

  Statement managed_digest(database.native_handle(),
      "UPDATE apply_runs SET managed_sha256 = ? WHERE apply_run_id = ?");
  managed_digest.bind_text(1, source_import::sha256_text(updates::managed_region(
      rendered_content, section_id)));
  managed_digest.bind_text(2, apply_run_id.value);
  static_cast<void>(managed_digest.step());

  Statement mark_applied(
      database.native_handle(),
      "UPDATE proposals SET article_id = ?, status = 'applied', applied_at = ? "
      "WHERE proposal_id = ? AND status = 'approved'");
  mark_applied.bind_text(1, article_id.value);
  mark_applied.bind_text(2, timestamp);
  mark_applied.bind_text(3, record.proposal_id.value);
  static_cast<void>(mark_applied.step());
  if (sqlite3_changes(database.native_handle()) != 1) {
    throw VaultError(VaultErrorKind::invalid_proposal_state,
                     "proposal is no longer approved");
  }

  // Indexing is intentionally last and is still inside the transaction. It
  // cannot become visible unless the article rename and every audit write have
  // already succeeded.
  write_search_entry(database, article_id,
                     make_search_entry(record.proposal.article.title,
                                       join_search_aliases(effective_aliases), rendered_content));
}

/// Approval and apply share the same identity checks. Canonicalize only the
/// effective update descriptor; immutable legacy proposal payloads stay intact.
void resolve_identity(sqlite3* connection, ProposalRecord& record) {
  if (record.article_id != record.proposal.article.article_id) {
    throw VaultError(VaultErrorKind::validation_failed,
                     "proposal article IDs do not match");
  }
  try {
    static_cast<void>(storage::resolve_concept(
        connection, record.proposal.article.title));
    record.proposal.article = storage::resolve_proposal_identity(
        connection, record.proposal);
  } catch (const storage::StorageError& error) {
    throw VaultError(VaultErrorKind::validation_failed, error.what());
  }
}

/// On case-sensitive filesystems, refuse sibling names that would alias the
/// destination on macOS/Windows. Existing aliases of the same physical file
/// are safe, including macOS's decomposed Unicode directory entries.
void validate_portable_destination(const std::filesystem::path& destination) {
  if (!std::filesystem::is_directory(destination.parent_path())) {
    return;
  }
  const auto utf8_name = destination.filename().u8string();
  const auto key = domain::concept_identity_key(std::string_view(
      reinterpret_cast<const char*>(utf8_name.data()), utf8_name.size()));
  for (const auto& entry : std::filesystem::directory_iterator(destination.parent_path())) {
    const auto sibling = entry.path().filename().u8string();
    std::string sibling_key;
    try {
      sibling_key = domain::concept_identity_key(std::string_view(
          reinterpret_cast<const char*>(sibling.data()), sibling.size()));
      // Windows ignores trailing ASCII spaces/dots in ordinary filenames.
      while (!sibling_key.empty() &&
             (sibling_key.back() == ' ' || sibling_key.back() == '.')) {
        sibling_key.pop_back();
      }
    } catch (const std::invalid_argument&) {
      continue;  // An unrelated non-UTF-8 user filename cannot alias this title.
    }
    if (sibling_key == key && entry.path() != destination &&
        (!std::filesystem::exists(destination) ||
         !std::filesystem::equivalent(entry.path(), destination))) {
      throw VaultError(VaultErrorKind::unsafe_write,
                       "article filename collides under portable Unicode/case rules");
    }
  }
}


/// Freeze all generation context, not just the quoted substrings. Historical
/// revisions remain readable; their exact recorded evidence must still match.
nlohmann::json verify_proposal_evidence(sqlite3* connection,
    const std::filesystem::path& root, const domain::ProjectConfig& config,
    const domain::ProposalId& proposal_id, source_import::RetainedFiles& files) {
  Statement rows(connection,
      "SELECT pe.page_id, pe.evidence_revision, pe.text_sha256, pe.image_sha256, pe.source_sha256, "
      "p.evidence_revision,p.text_sha256,p.image_sha256,p.text,p.image_path,v.sha256,v.stored_path "
      "FROM proposal_evidence pe JOIN source_pages p ON p.page_id = pe.page_id "
      "JOIN source_versions v ON v.source_version_id = p.source_version_id "
      "WHERE pe.proposal_id = ? ORDER BY pe.page_id");
  rows.bind_text(1, proposal_id.value);
  auto result = nlohmann::json::array();
  while (rows.step() == SQLITE_ROW) {
    if (rows.integer(1) != rows.integer(5) || rows.text(2) != rows.text(6) ||
        rows.text(3) != rows.text(7) || rows.text(4) != rows.text(10) ||
        rows.is_null(3) != rows.is_null(9) ||
        !domain::is_valid_source_text(rows.text(8)) ||
        source_import::sha256_text(rows.text(8)) != rows.text(2)) {
      throw VaultError(VaultErrorKind::validation_failed, "captured proposal evidence changed; compile and review again");
    }
    try {
      files.verify(root / config.paths.sources,
          root / domain::path_from_utf8(rows.text(11)), rows.text(4));
      if (!rows.is_null(9)) files.verify(root / config.paths.cache,
          root / domain::path_from_utf8(rows.text(9)), rows.text(3));
    } catch (const std::exception& error) {
      throw VaultError(VaultErrorKind::validation_failed, error.what());
    }
    result.push_back({rows.text(0),rows.integer(1),rows.text(2),rows.text(3),rows.text(4)});
  }
  Statement cited(connection,
      "SELECT p.page_id,p.evidence_revision,p.text,p.text_sha256,p.image_path,p.image_sha256,"
      "p.text_status,v.sha256,v.stored_path FROM source_pages p JOIN source_versions v "
      "ON v.source_version_id = p.source_version_id WHERE p.page_id IN "
      "(SELECT page_id FROM proposal_citations WHERE proposal_id = ?) ORDER BY p.page_id");
  cited.bind_text(1, proposal_id.value);
  while (cited.step() == SQLITE_ROW) {
    if (!domain::is_valid_source_text(cited.text(2)) ||
        source_import::sha256_text(cited.text(2)) != cited.text(3) ||
        (cited.text(6) != "native" && cited.text(6) != "reviewed") ||
        cited.is_null(4) != cited.is_null(5)) {
      throw VaultError(VaultErrorKind::validation_failed, "cited page is corrupt or has not been reviewed");
    }
    try {
      files.verify(root / config.paths.sources,
          root / domain::path_from_utf8(cited.text(8)), cited.text(7));
      if (!cited.is_null(4)) files.verify(root / config.paths.cache,
          root / domain::path_from_utf8(cited.text(4)), cited.text(5));
    } catch (const std::exception& error) {
      throw VaultError(VaultErrorKind::validation_failed, error.what());
    }
    result.push_back({"cited",cited.text(0),cited.integer(1),cited.text(3),cited.text(5),cited.text(6),cited.text(7)});
  }
  return result;
}

/// Even a restore to identical historical bytes is a new publication event.
/// Binding its commit marker prevents an old approval/restore token from
/// becoming valid again when the active apply pointer cycles back (A-B-A).
std::string latest_file_operation(sqlite3* connection, const domain::ArticleId& article) {
  Statement row(connection,
      "SELECT operation_id FROM file_operations WHERE article_id=? ORDER BY rowid DESC LIMIT 1");
  row.bind_text(1,article.value);
  return row.step()==SQLITE_ROW ? row.text(0) : "";
}

struct PreparedArticle {
  ProposalRecord record;
  CitationState citations;
  domain::ArticleId article_id;
  std::filesystem::path destination;
  std::optional<std::string> before;
  std::string after;
  std::vector<std::string> aliases;
};

/// Shared read-only preparation; all mutation is performed by apply afterward.
PreparedArticle prepare_article(sqlite3* connection,
    const std::filesystem::path& root, const domain::ProjectConfig& config,
    const domain::ProposalId& proposal_id, const ApplyOptions& options,
    ArticlePreview& preview, source_import::RetainedFiles& files) {
    auto record = load_proposal(connection, proposal_id);
    if (!domain::is_valid_id(proposal_id.value,"prp_")) {
      throw VaultError(VaultErrorKind::validation_failed,"proposal ID is not a canonical ULID");
    }
    if (record.status != "pending" && record.status != "approved") {
      preview.issues.push_back({"/status", "only pending or approved proposals have an approvable preview"});
    }
    resolve_identity(connection, record);
    try {
      updates::validate_base(connection, root, config, proposal_id, record.proposal);
    } catch (const std::invalid_argument& error) {
      throw VaultError(VaultErrorKind::validation_failed, error.what());
    }

    std::optional<ArticleRecord> existing_article;
    domain::ArticleId article_id;
    if (record.operation == domain::ProposalOperation::create_article) {
      if (record.article_id || record.proposal.article.article_id) {
        throw VaultError(
            VaultErrorKind::validation_failed,
            "create proposal must not identify an existing article");
      }
      article_id = {"art_" + proposal_id.value.substr(4)};
    } else {
      if (!record.article_id || !record.proposal.article.article_id ||
          *record.article_id != *record.proposal.article.article_id) {
        throw VaultError(VaultErrorKind::validation_failed,
                         "update proposal article IDs do not match");
      }
      existing_article =
          load_article(connection, *record.article_id);
      if (!existing_article ||
          existing_article->title != record.proposal.article.title ||
          existing_article->slug != record.proposal.article.slug) {
        throw VaultError(VaultErrorKind::validation_failed,
                         "update proposal does not match its stored article");
      }
      article_id = *record.article_id;
    }

    const auto candidate_path = domain::concept_filename(record.proposal.article.title);
    const auto relative_vault_path = existing_article
                                         ? existing_article->vault_path
                                         : config.paths.vault / candidate_path;
    if (!is_safe_relative(relative_vault_path)) {
      throw VaultError(VaultErrorKind::unsafe_write,
                       "article path is not project-relative");
    }

    try {
      storage::validate_concept_destination(connection, relative_vault_path, article_id);
    } catch (const storage::StorageError& error) {
      throw VaultError(VaultErrorKind::validation_failed, error.what());
    }

    preview.article_id = article_id;
    preview.destination = relative_vault_path;
    const auto vault_root = root / config.paths.vault;
    const auto article_path = root / relative_vault_path;
    validate_portable_destination(article_path);
    if (!is_within(vault_root, article_path) ||
        std::filesystem::is_symlink(article_path)) {
      throw VaultError(VaultErrorKind::unsafe_write,
                       "article destination escapes the configured vault");
    }
    if (std::filesystem::exists(article_path) &&
        !std::filesystem::is_regular_file(article_path)) {
      throw VaultError(VaultErrorKind::unsafe_write,
                       "article destination is not a regular file");
    }

    const auto citation_state =
        load_citation_state(connection, record, config, root / config.paths.vault);
    validate_normalized_citations(record, citation_state);
    std::optional<std::string> previous_content;
    if (std::filesystem::exists(article_path)) {
      previous_content = read_file(article_path);
      preview.before = previous_content;
      preview.untracked_collision = !existing_article.has_value();
      // Collision bytes enter the diff even though a create renderer does not
      // consume them. Validate both tracked and untracked files before diffing
      // so diagnostic JSON never contains invalid UTF-8 or embedded NULs.
      if (!domain::is_valid_source_text(*previous_content)) {
        throw VaultError(VaultErrorKind::validation_failed,
                         "existing article must be UTF-8 without embedded NULs; preserve it and repair its encoding before review");
      }
    } else if (existing_article) {
      throw VaultError(VaultErrorKind::unsafe_write,
                       "tracked article file is missing");
    }


    const auto rendered = render_article(record.proposal, article_id, config.vault,
        citation_state, existing_article ? previous_content : std::nullopt);
    preview.after = rendered.content;
    preview.diff = rendered_diff(previous_content.value_or(""), rendered.content,
                                 domain::path_to_utf8(relative_vault_path));
    preview.allow_overwrite_user_file = options.allow_overwrite_user_file;
    if (preview.untracked_collision && !options.allow_overwrite_user_file) {
      preview.issues.push_back({"/destination", "untracked collision; preview and approve with --allow-overwrite-user-file only after reviewing the complete replacement"});
    }

    // Verify sources and already copied evidence without creating directories
    // or copying bytes. The same checks run again when apply rebuilds preview.
    for (const auto& [unused, source] : citation_state.pages) {
      static_cast<void>(unused);
      try {
        files.verify(root / config.paths.sources,
            root / source.stored_path, source.source_sha256);
        const auto retained = root / source.stored_path;
        const auto copied = vault_root / source.vault_source_path;
        if (std::filesystem::is_symlink(retained) || std::filesystem::is_symlink(copied)) {
          throw std::invalid_argument("source copy or retained source is a symlink; restore a regular verified file");
        }
        if (!is_within(vault_root, copied)) throw std::invalid_argument("copied source escapes the vault");
        if (is_within(article_path, copied) || is_within(copied, article_path)) {
          throw std::invalid_argument("article destination overlaps copied source storage");
        }
        for (auto parent = copied.parent_path(); !parent.empty();) {
          if (std::filesystem::exists(parent) && !std::filesystem::is_directory(parent)) {
            throw std::invalid_argument("copied source parent is not a directory");
          }
          const auto next = parent.parent_path();
          // A trailing separator can prevent lexical equality with vault_root;
          // always stop at the filesystem root as well as the owning vault.
          if (parent == vault_root || next == parent) break;
          parent = next;
        }
        if (std::filesystem::exists(copied)) {
          files.verify(vault_root, copied, source.source_sha256);
        }
      } catch (const std::exception& error) {
        throw VaultError(VaultErrorKind::validation_failed, error.what());
      }
    }
    const auto frozen = verify_proposal_evidence(connection, root, config, proposal_id, files);
    const nlohmann::json contract{{"proposal_id", proposal_id.value}, {"article_id", article_id.value},
        {"destination", domain::path_to_utf8(relative_vault_path)}, {"config", config},
        {"last_file_operation",latest_file_operation(connection,article_id)},
        {"before_sha256", previous_content ? nlohmann::json(source_import::sha256_text(*previous_content)) : nlohmann::json(nullptr)},
        {"after_sha256", source_import::sha256_text(rendered.content)},
        {"allow_overwrite_user_file", options.allow_overwrite_user_file}, {"evidence", frozen}};
    preview.token = source_import::sha256_text(contract.dump());
    preview.valid = preview.issues.empty();
    return {std::move(record), citation_state, article_id, relative_vault_path,
            previous_content, rendered.content, rendered.aliases};
}

void require_valid_preview(const ArticlePreview& preview) {
  if (!preview.valid) {
    throw VaultError(VaultErrorKind::validation_failed,
                     preview.issues.empty() ? "preview is invalid" : preview.issues.front().message);
  }
}

struct RestoreState {
  domain::ArticleId article_id;
  domain::ProposalId proposal_id;
  std::filesystem::path destination;
  std::optional<std::string> before;
  std::string after;
  std::string aliases;
  std::string title;
  std::string current_run;
  std::string token;
  std::vector<storage::FileCopy> copies;
};

/// Historical snapshots are exact approved bytes, never regenerated. Restore
/// checks immutable evidence again and binds the user's current file into its
/// review token so an old preview cannot clobber a newer edit.
RestoreState prepare_restore(storage::Database& database, const std::filesystem::path& root,
    const domain::ProjectConfig& config, const domain::RunId& run) {
  if (!domain::is_valid_id(run.value,"run_")) throw VaultError(VaultErrorKind::validation_failed,"invalid apply run ID");
  source_import::RetainedFiles files;
  Statement row(database.native_handle(),
      "SELECT r.article_id,r.proposal_id,a.vault_path,s.content,s.aliases,r.new_content_sha256,a.title,a.current_apply_run_id,s.vault_config "
      "FROM apply_runs r JOIN articles a ON a.article_id=r.article_id "
      "LEFT JOIN article_snapshots s ON s.apply_run_id=r.apply_run_id WHERE r.apply_run_id=?");
  row.bind_text(1, run.value);
  if (row.step() != SQLITE_ROW) throw VaultError(VaultErrorKind::proposal_not_found,"apply history does not exist");
  if (row.is_null(3)) throw VaultError(VaultErrorKind::validation_failed,
      "legacy apply has no exact post-apply snapshot; preserve its recorded backup for manual review");
  if (nlohmann::json::parse(row.text(8)) != nlohmann::json(config).at("vault")) {
    throw VaultError(VaultErrorKind::validation_failed,
        "historical vault rendering configuration differs; restore that configuration before restoring its exact source links/markers");
  }
  RestoreState state;
  state.article_id = {row.text(0)}; state.proposal_id = {row.text(1)};
  state.destination = domain::path_from_utf8(row.text(2)); state.after = row.text(3);
  state.aliases = row.text(4); state.title = row.text(6); state.current_run = row.text(7);
  if (!is_safe_relative(state.destination) || !is_within(root / config.paths.vault, root / state.destination) ||
      std::filesystem::is_symlink(root / state.destination)) {
    throw VaultError(VaultErrorKind::unsafe_write,"restore destination is unsafe");
  }
  validate_portable_destination(root / state.destination);
  if (!domain::is_valid_source_text(state.after) || source_import::sha256_text(state.after) != row.text(5)) {
    throw VaultError(VaultErrorKind::validation_failed,"historical snapshot digest/encoding is corrupt");
  }
  storage::validate_concept_destination(database.native_handle(), state.destination, state.article_id);
  if (std::filesystem::exists(root / state.destination)) state.before = read_file(root / state.destination);
  if (state.before && !domain::is_valid_source_text(*state.before)) {
    throw VaultError(VaultErrorKind::validation_failed,"current article encoding must be repaired before reviewed restoration");
  }
  const auto proposal = load_proposal(database.native_handle(),state.proposal_id);
  const auto citations = load_citation_state(database.native_handle(), proposal, config,
                                             root / config.paths.vault);
  validate_normalized_citations(proposal,citations);
  std::set<std::filesystem::path> planned;
  for (const auto& [page,source] : citations.pages) {
    static_cast<void>(page);
    files.verify(root / config.paths.sources,root / source.stored_path,source.source_sha256);
    // The snapshot's exact bytes may link to a legacy or a readable copy name,
    // whichever existed when it was applied. Make sure each one it uses exists.
    const auto extension = source_copy_extension(source.original_filename, source.source_kind);
    std::vector<std::filesystem::path> targets;
    for (const auto& name : {legacy_source_copy_name(source.source_id, source.source_version_id, extension),
                             readable_source_copy_name(source.display_name, source.source_sha256, extension)}) {
      const auto relative = config.vault.source_directory / name;
      if (state.after.find("](" + source_link_target(relative)) != std::string::npos) targets.push_back(relative);
    }
    if (targets.empty()) targets.push_back(source.vault_source_path);
    for (const auto& target : targets) {
      const auto dest = config.paths.vault / target;
      if (is_within(root / state.destination, root / dest) || is_within(root / dest, root / state.destination)) {
        throw VaultError(VaultErrorKind::unsafe_write,"restore article overlaps source copy storage");
      }
      if (std::filesystem::exists(root / dest)) {
        files.verify(root / config.paths.vault,root / dest,source.source_sha256);
      } else if (planned.insert(dest).second) {
        state.copies.push_back({source.stored_path,dest,source.source_sha256});
      }
    }
  }
  const auto evidence = verify_proposal_evidence(database.native_handle(),root,config,state.proposal_id,files);
  const nlohmann::json binding{{"restore_run",run.value},{"article",state.article_id.value},
      {"destination",domain::path_to_utf8(state.destination)}, {"config",config},
      {"current_apply_run",state.current_run},
      {"last_file_operation",latest_file_operation(database.native_handle(),state.article_id)}, {"before",state.before ? nlohmann::json(source_import::sha256_text(*state.before)) : nlohmann::json(nullptr)},
      {"after",row.text(5)},{"aliases",state.aliases},{"evidence",evidence}};
  state.token = source_import::sha256_text(binding.dump());
  return state;
}

nlohmann::json restore_document(const RestoreState& state, const domain::RunId& run) {
  return {{"apply_run_id",run.value},{"article_id",state.article_id.value},
      {"current_apply_run_id",state.current_run},{"destination",domain::path_to_utf8(state.destination)},
      {"before",state.before ? nlohmann::json(*state.before) : nlohmann::json(nullptr)},
      {"after",state.after}, {"diff",rendered_diff(state.before.value_or(""),state.after,domain::path_to_utf8(state.destination))},
      {"preview_sha256",state.token}};
}

/// Preview every pending proposal inside the caller's transaction, so batch
/// preview and batch approval classify proposals identically.
BatchPreview pending_previews(sqlite3* connection, const std::filesystem::path& root,
                              const domain::ProjectConfig& config) {
  std::vector<domain::ProposalId> pending;
  {
    Statement statement(connection,
                        "SELECT proposal_id FROM proposals WHERE status = 'pending' ORDER BY proposal_id");
    while (statement.step() == SQLITE_ROW) pending.push_back({statement.text(0)});
  }
  BatchPreview batch;
  source_import::RetainedFiles files;
  for (const auto& proposal_id : pending) {
    ArticlePreview preview{.proposal_id = proposal_id};
    try {
      static_cast<void>(prepare_article(connection, root, config, proposal_id, {}, preview, files));
    } catch (const std::exception& error) {
      // Same treatment as PreviewService: an unrenderable proposal is shown
      // with its reason instead of hiding the rest of the batch.
      preview.valid = false;
      preview.issues.push_back({"/preview", error.what()});
    }
    if (preview.valid) {
      batch.proposals.push_back(std::move(preview));
    } else {
      if (preview.issues.empty()) preview.issues.push_back({"/preview", "preview is invalid"});
      batch.excluded.push_back(std::move(preview));
    }
  }
  if (!batch.proposals.empty()) batch.token = batch_token(batch.proposals);
  return batch;
}

/// Record one approval of an exact preview; the caller owns the transaction.
void record_approval(sqlite3* connection, const domain::ProposalId& proposal_id,
                     const std::string& token, const bool allow_overwrite_user_file) {
  Statement approval(connection,
      "INSERT INTO proposal_approvals(proposal_id,preview_sha256,allow_overwrite_user_file) VALUES (?,?,?) "
      "ON CONFLICT(proposal_id) DO UPDATE SET preview_sha256=excluded.preview_sha256,allow_overwrite_user_file=excluded.allow_overwrite_user_file");
  approval.bind_text(1, proposal_id.value);
  approval.bind_text(2, token);
  approval.bind_integer(3, allow_overwrite_user_file ? 1 : 0);
  static_cast<void>(approval.step());
  Statement statement(connection,
      "UPDATE proposals SET status = 'approved', reviewed_at = ? "
      "WHERE proposal_id = ? AND status = 'pending'");
  statement.bind_text(1, utc_now());
  statement.bind_text(2, proposal_id.value);
  static_cast<void>(statement.step());
  if (sqlite3_changes(connection) != 1) {
    throw VaultError(VaultErrorKind::invalid_proposal_state,
                     "only a pending proposal can be approved");
  }
}

} // namespace

std::string batch_token(const std::vector<ArticlePreview>& proposals) {
  std::vector<std::pair<std::string, std::string>> items;
  items.reserve(proposals.size());
  for (const auto& preview : proposals) items.emplace_back(preview.proposal_id.value, preview.token);
  std::ranges::sort(items);
  auto list = nlohmann::json::array();
  for (const auto& [proposal_id, token] : items) {
    list.push_back({{"proposal_id", proposal_id}, {"preview_sha256", token}});
  }
  // nlohmann::json orders object keys, so this serialization is canonical.
  return source_import::sha256_text(
      nlohmann::json{{"kind", "kc-batch-approval-v1"}, {"items", list}}.dump());
}

std::string_view to_string(const BatchApplyOutcome value) {
  switch (value) {
    case BatchApplyOutcome::applied: return "applied";
    case BatchApplyOutcome::failed: return "failed";
    case BatchApplyOutcome::skipped: return "skipped";
    case BatchApplyOutcome::not_attempted: return "not_attempted";
  }
  return "not_attempted";
}

PreviewService::PreviewService(std::filesystem::path root)
    : root_(std::filesystem::absolute(std::move(root)).lexically_normal()), config_(read_config(root_)) {}

ArticlePreview PreviewService::preview(const domain::ProposalId& proposal_id,
                                       const ApplyOptions& options) const {
  source_import::RetainedFiles files;
  return preview(proposal_id, options, files);
}

ArticlePreview PreviewService::preview(const domain::ProposalId& proposal_id,
                                       const ApplyOptions& options,
    source_import::RetainedFiles& files) const {
  ArticlePreview preview{.proposal_id = proposal_id};
  storage::Database database(checked_state_path(root_, config_), storage::OpenMode::read_only);
  database.execute("BEGIN;");
  try {
    static_cast<void>(prepare_article(database.native_handle(), root_, config_, proposal_id, options, preview, files));
    Statement approval(database.native_handle(), "SELECT preview_sha256 FROM proposal_approvals WHERE proposal_id = ?");
    approval.bind_text(1, proposal_id.value);
    if (approval.step() == SQLITE_ROW) preview.matches_approval = approval.text(0) == preview.token;
    database.execute("COMMIT;");
  } catch (const VaultError& error) {
    database.execute("ROLLBACK;");
    if (error.kind() == VaultErrorKind::proposal_not_found) throw;
    preview.valid = false;
    preview.issues.push_back({"/preview", error.what()});
  } catch (const std::exception& error) {
    database.execute("ROLLBACK;");
    preview.valid = false;
    preview.issues.push_back({"/preview", error.what()});
  }
  return preview;
}

BatchPreview PreviewService::preview_pending() const {
  storage::Database database(checked_state_path(root_, config_), storage::OpenMode::read_only);
  database.execute("BEGIN;");
  try {
    auto batch = pending_previews(database.native_handle(), root_, config_);
    database.execute("COMMIT;");
    return batch;
  } catch (...) {
    database.execute("ROLLBACK;");
    throw;
  }
}

nlohmann::json batch_preview_json(const BatchPreview& batch) {
  auto proposals = nlohmann::json::array();
  for (const auto& preview : batch.proposals) proposals.push_back(preview_json(preview));
  auto excluded = nlohmann::json::array();
  for (const auto& preview : batch.excluded) excluded.push_back(preview_json(preview));
  return {{"batch_sha256", batch.token.empty() ? nlohmann::json(nullptr) : nlohmann::json(batch.token)},
          {"proposals", proposals},
          {"excluded", excluded}};
}

nlohmann::json preview_json(const ArticlePreview& preview) {
  auto issues = nlohmann::json::array();
  for (const auto& issue : preview.issues) issues.push_back({{"path",issue.path},{"message",issue.message}});
  return {{"proposal_id",preview.proposal_id.value},
      {"article_id", preview.article_id ? nlohmann::json(preview.article_id->value) : nlohmann::json(nullptr)},
      {"destination",domain::path_to_utf8(preview.destination)}, {"valid",preview.valid},
      {"untracked_collision",preview.untracked_collision}, {"allow_overwrite_user_file",preview.allow_overwrite_user_file},
      {"before",preview.before && domain::is_valid_source_text(*preview.before) ? nlohmann::json(*preview.before) : nlohmann::json(nullptr)},
      {"before_sha256",preview.before ? nlohmann::json(source_import::sha256_text(*preview.before)) : nlohmann::json(nullptr)},
      {"after_sha256",preview.after ? nlohmann::json(source_import::sha256_text(*preview.after)) : nlohmann::json(nullptr)},
      {"after",preview.after ? nlohmann::json(*preview.after) : nlohmann::json(nullptr)},
      {"diff",preview.diff}, {"preview_sha256",preview.token.empty() ? nlohmann::json(nullptr) : nlohmann::json(preview.token)},
      {"matches_approval",preview.matches_approval ? nlohmann::json(*preview.matches_approval) : nlohmann::json(nullptr)},
      {"issues",issues}};
}

VaultWriter::VaultWriter(std::filesystem::path project_root, storage::DurableObserver observer)
    : project_root_(std::filesystem::absolute(std::move(project_root))
                        .lexically_normal()),
      config_(read_config(project_root_)), observer_(std::move(observer)) {
  if (!std::filesystem::is_regular_file(checked_state_path(project_root_, config_))) {
    throw VaultError(
        VaultErrorKind::invalid_project,
        "project state database does not exist; run 'kc init' first");
  }
  const auto vault_root = project_root_ / config_.paths.vault;
  if (!std::filesystem::is_directory(vault_root) ||
      !is_within(project_root_, vault_root)) {
    throw VaultError(VaultErrorKind::invalid_project,
                     "configured vault is missing or escapes the project");
  }
  if (!domain::safe_managed_section_id(config_.vault.generated_section_id)) {
    throw VaultError(VaultErrorKind::invalid_project,
                     "generated section ID is not safe for a Markdown marker");
  }
}

ArticlePreview VaultWriter::preview(const domain::ProposalId& proposal_id, const ApplyOptions& options) const {
  return PreviewService(project_root_).preview(proposal_id, options);
}

void VaultWriter::approve(const domain::ProposalId &proposal_id,
                          const std::string& preview_token, const ApplyOptions& options) {
  try {
    storage::Database database(checked_state_path(project_root_, config_));
    Transaction transaction(database);
    auto record = load_proposal(database.native_handle(), proposal_id);
    if (record.status != "pending") {
      throw VaultError(VaultErrorKind::invalid_proposal_state,
                       "only a pending proposal can be approved");
    }
    ArticlePreview preview{.proposal_id = proposal_id};
    source_import::RetainedFiles files;
    static_cast<void>(prepare_article(database.native_handle(), project_root_, config_, proposal_id, options, preview, files));
    require_valid_preview(preview);
    if (preview_token.empty() || preview_token != preview.token) {
      throw VaultError(VaultErrorKind::validation_failed,
          "preview token is missing or changed; inspect proposal show and approve its exact --preview token");
    }
    record_approval(database.native_handle(), proposal_id, preview.token,
                    options.allow_overwrite_user_file);
    transaction.commit();
  } catch (const storage::StorageError &error) {
    throw VaultError(VaultErrorKind::state_error,
                     "could not approve proposal: " +
                         std::string(error.what()));
  }
}

std::vector<domain::ProposalId> VaultWriter::approve_pending(const std::string& batch_token) {
  try {
    storage::Database database(checked_state_path(project_root_, config_));
    // Rebuild and approve under one write lock: no proposal can be compiled,
    // rejected, or applied between the token check and the approvals.
    Transaction transaction(database);
    const auto batch = pending_previews(database.native_handle(), project_root_, config_);
    if (batch.proposals.empty()) {
      throw VaultError(VaultErrorKind::invalid_proposal_state,
                       "no pending proposal can be approved; run 'kc proposal preview --all-pending'");
    }
    if (batch_token.empty() || batch_token != batch.token) {
      throw VaultError(VaultErrorKind::validation_failed,
          "batch preview token is missing or changed; run 'kc proposal preview --all-pending' "
          "and approve its exact --preview token");
    }
    std::vector<domain::ProposalId> approved;
    for (const auto& preview : batch.proposals) {
      record_approval(database.native_handle(), preview.proposal_id, preview.token, false);
      approved.push_back(preview.proposal_id);
    }
    transaction.commit();
    return approved;
  } catch (const storage::StorageError &error) {
    throw VaultError(VaultErrorKind::state_error,
                     "could not approve proposals: " + std::string(error.what()));
  }
}

std::vector<BatchApplyItem> VaultWriter::apply_approved(
    const std::function<void(const BatchApplyItem&)>& on_item) {
  std::vector<BatchApplyItem> items;
  try {
    storage::Database database(checked_state_path(project_root_, config_),
                               storage::OpenMode::read_only);
    Statement statement(database.native_handle(),
        "SELECT p.proposal_id, COALESCE(a.allow_overwrite_user_file, 0) FROM proposals p "
        "LEFT JOIN proposal_approvals a ON a.proposal_id = p.proposal_id "
        "WHERE p.status = 'approved' ORDER BY p.proposal_id");
    while (statement.step() == SQLITE_ROW) {
      BatchApplyItem item{.proposal_id = {statement.text(0)}};
      if (statement.integer(1) != 0) {
        // Replacing a user's file needs the flag at apply time too.
        item.outcome = BatchApplyOutcome::skipped;
        item.error = "approved with --allow-overwrite-user-file; apply it on its own with that flag";
      }
      items.push_back(std::move(item));
    }
  } catch (const storage::StorageError &error) {
    throw VaultError(VaultErrorKind::state_error,
                     "could not read approved proposals: " + std::string(error.what()));
  }

  bool stopped = false;
  for (auto& item : items) {
    if (item.outcome == BatchApplyOutcome::skipped) {
      // Reported in order with the others below.
    } else if (stopped) {
      item.outcome = BatchApplyOutcome::not_attempted;
    } else {
      try {
        item.result = apply(item.proposal_id);
        item.outcome = BatchApplyOutcome::applied;
      } catch (const VaultError& error) {
        item.outcome = BatchApplyOutcome::failed;
        item.error_kind = error.kind();
        item.error = error.what();
        stopped = true;
      }
    }
    if (on_item) on_item(item);
  }
  return items;
}

ApplyResult VaultWriter::apply(const domain::ProposalId &proposal_id,
                               const ApplyOptions &options) {
  try {
    storage::Database database(checked_state_path(project_root_, config_));
    // Serialize approval-state validation, the filesystem replacement, and
    // durable state publication. A second process cannot race the same
    // approved proposal and later roll back over the first process's result.
    Transaction application_transaction(database);
    auto record = load_proposal(database.native_handle(), proposal_id);
    if (record.status != "approved") {
      throw VaultError(VaultErrorKind::invalid_proposal_state,
                       "only an approved proposal can be applied");
    }

    ArticlePreview preview{.proposal_id = proposal_id};
    source_import::RetainedFiles evidence;
    const auto prepared = prepare_article(database.native_handle(), project_root_, config_, proposal_id, options, preview, evidence);
    require_valid_preview(preview);
    Statement approval(database.native_handle(), "SELECT preview_sha256 FROM proposal_approvals WHERE proposal_id = ?");
    approval.bind_text(1, proposal_id.value);
    if (approval.step() != SQLITE_ROW || approval.text(0) != preview.token) {
      throw VaultError(VaultErrorKind::validation_failed,
          "approved preview changed or is missing; revoke approval, preview and approve again");
    }
    record = prepared.record;
    const auto article_id = prepared.article_id;
    const auto relative_vault_path = prepared.destination;
    const auto article_path = project_root_ / relative_vault_path;
    const auto& previous_content = prepared.before;
    const auto& rendered_content = prepared.after;
    const auto& effective_aliases = prepared.aliases;
    const auto& citation_state = prepared.citations;

    // Journal creation precedes backups/source copies/staging. Existing source
    // copies are never listed as owned artifacts and survive a rollback.
    std::vector<storage::FileCopy> copies;
    std::set<std::filesystem::path> planned;
    for (const auto& [page, source] : citation_state.pages) {
      static_cast<void>(page);
      const auto destination = config_.paths.vault / source.vault_source_path;
      // Pages of one source share a copy; list it in the journal only once.
      if (!std::filesystem::exists(project_root_ / destination) &&
          planned.insert(destination).second) {
        copies.push_back({source.stored_path, destination, source.source_sha256});
      }
    }
    const auto apply_run_id = domain::generate_run_id();
    const auto previous_sha256 = previous_content ? std::optional<domain::Sha256>{source_import::sha256_text(*previous_content)} : std::nullopt;
    const auto new_sha256 = source_import::sha256_text(rendered_content);
    storage::FileOperation files(project_root_, config_, apply_run_id.value,
        relative_vault_path, previous_content, rendered_content, copies, observer_);
    const auto backup_path = files.backup_path();
    // Caught failures and process death follow the same recovery protocol.
    // Destruction rolls SQLite back; the journal remains until a fresh open can
    // inspect the authoritative commit marker under a new write transaction.
    files.prepare();
    files.replace();
    if (observer_) observer_("before_database_publish");
    persist_success(database, record, article_id, relative_vault_path,
                    apply_run_id, previous_sha256, new_sha256, backup_path,
                    rendered_content, effective_aliases, config_.vault.generated_section_id);
    const auto aliases = join_search_aliases(effective_aliases);
    Statement snapshot(database.native_handle(),
        "INSERT INTO article_snapshots(apply_run_id,content,aliases,vault_config) VALUES (?,?,?,?)");
    snapshot.bind_text(1, apply_run_id.value);
    snapshot.bind_text(2, rendered_content);
    snapshot.bind_text(3, aliases);
    snapshot.bind_text(4, nlohmann::json(config_).at("vault").dump());
    static_cast<void>(snapshot.step());
    Statement current(database.native_handle(),
        "UPDATE articles SET current_apply_run_id=? WHERE article_id=?");
    current.bind_text(1, apply_run_id.value); current.bind_text(2, article_id.value);
    static_cast<void>(current.step());
    Statement marker(database.native_handle(),
        "INSERT INTO file_operations(operation_id,operation_kind,article_id,completed_at) VALUES (?,'apply',?,?)");
    marker.bind_text(1, apply_run_id.value); marker.bind_text(2, article_id.value); marker.bind_text(3, utc_now());
    static_cast<void>(marker.step());
    if (observer_) observer_("after_database_publish");
    if (observer_) observer_("before_database_commit");
    // Check once more after publication work. Native exchange also checked the
    // displaced bytes, so an editor's atomic save in the final rename gap is
    // detected. Later saves after this check are user edits of a committed file.
    if (read_file(article_path) != rendered_content) {
      throw VaultError(VaultErrorKind::unsafe_write, "article changed before database commit; recovery will preserve user bytes");
    }
    application_transaction.commit();
    if (observer_) observer_("after_database_commit");
    // Cleanup also participates in writer serialization. A project opener may
    // have already cleaned this committed journal; finish is idempotent, and
    // no opener can read/delete it concurrently while this lock is held.
    Transaction cleanup_transaction(database);
    files.finish();
    cleanup_transaction.commit();

    return {.apply_run_id = apply_run_id,
            .proposal_id = proposal_id,
            .article_id = article_id,
            .vault_path = relative_vault_path,
            .backup_path = backup_path,
            .content_sha256 = new_sha256};
  } catch (...) {
    const auto original = std::current_exception();
    try {
      storage::Database recovery(checked_state_path(project_root_,config_));
    } catch (const std::exception& recovery_error) {
      throw VaultError(VaultErrorKind::unsafe_write,
          "apply failed and recovery needs attention: " + std::string(recovery_error.what()));
    }
    try { std::rethrow_exception(original); }
    catch (const VaultError&) { throw; }
    catch (const storage::StorageError& error) {
      throw VaultError(VaultErrorKind::state_error,"could not apply durable state: " + std::string(error.what()));
    }
    catch (const std::exception& error) {
      throw VaultError(VaultErrorKind::unsafe_write,"vault application failed: " + std::string(error.what()));
    }
  }
}

nlohmann::json VaultWriter::recovery_inventory() const {
  storage::Database database(checked_state_path(project_root_,config_),storage::OpenMode::read_only);
  std::set<std::string> recorded_backups;
  Statement refs(database.native_handle(),
      "SELECT backup_path FROM apply_runs WHERE backup_path IS NOT NULL UNION SELECT backup_path FROM restore_runs WHERE backup_path IS NOT NULL");
  while (refs.step()==SQLITE_ROW) recorded_backups.insert(refs.text(0));
  auto retained = nlohmann::json::array();
  const auto backups = project_root_ / config_.paths.cache / "backups";
  if (std::filesystem::is_directory(backups)) {
    for (const auto& entry : std::filesystem::recursive_directory_iterator(backups)) {
      if (!entry.is_regular_file() || entry.is_symlink()) continue;
      const auto relative=domain::path_to_utf8(entry.path().lexically_relative(project_root_));
      if (!recorded_backups.contains(relative)) retained.push_back({{"path",relative},{"kind","unreferenced_backup"}});
    }
  }
  const auto vault=project_root_/config_.paths.vault;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(vault)) {
    if (!entry.is_regular_file() || entry.is_symlink()) continue;
    const auto name=entry.path().filename().string();
    if (name.find(".tmp-")!=std::string::npos || name.find(".kc-")!=std::string::npos) {
      retained.push_back({{"path",domain::path_to_utf8(entry.path().lexically_relative(project_root_))},{"kind","unowned_or_legacy_temporary"}});
    }
  }
  auto conflicts=nlohmann::json::array();
  const auto archive=project_root_/config_.paths.cache/"recovery-conflicts";
  if (std::filesystem::is_directory(archive)) for (const auto& entry : std::filesystem::directory_iterator(archive)) {
    if (entry.is_regular_file() && !entry.is_symlink()) conflicts.push_back(domain::path_to_utf8(entry.path().lexically_relative(project_root_)));
  }
  return {{"retained_artifacts",retained},{"conflict_archives",conflicts},
      {"source_copy_policy","journal-owned uncommitted copies are removed; historical and unowned source copies are retained for citation/restore safety"}};
}

nlohmann::json VaultWriter::history(const std::optional<domain::ArticleId>& article) const {
  storage::Database database(checked_state_path(project_root_,config_),storage::OpenMode::read_only);
  Statement rows(database.native_handle(),
      "SELECT r.apply_run_id,r.proposal_id,r.article_id,r.applied_at,r.backup_path,r.new_content_sha256,"
      "a.current_apply_run_id=r.apply_run_id,s.apply_run_id IS NOT NULL FROM apply_runs r "
      "JOIN articles a ON a.article_id=r.article_id LEFT JOIN article_snapshots s ON s.apply_run_id=r.apply_run_id "
      "WHERE (?='' OR r.article_id=?) ORDER BY r.rowid");
  rows.bind_text(1,article ? article->value : ""); rows.bind_text(2,article ? article->value : "");
  auto revisions = nlohmann::json::array();
  while (rows.step() == SQLITE_ROW) {
    revisions.push_back({{"apply_run_id",rows.text(0)},{"proposal_id",rows.text(1)},{"article_id",rows.text(2)},
        {"applied_at",rows.text(3)},{"backup_path",rows.is_null(4) ? nlohmann::json(nullptr) : nlohmann::json(rows.text(4))},
        {"content_sha256",rows.text(5)},{"current",rows.integer(6)!=0},{"restorable",rows.integer(7)!=0}});
  }
  Statement restored(database.native_handle(),
      "SELECT restore_run_id,article_id,from_apply_run_id,to_apply_run_id,restored_at,backup_path "
      "FROM restore_runs WHERE (?='' OR article_id=?) ORDER BY rowid");
  restored.bind_text(1,article ? article->value : ""); restored.bind_text(2,article ? article->value : "");
  auto restores = nlohmann::json::array();
  while (restored.step()==SQLITE_ROW) restores.push_back({{"restore_run_id",restored.text(0)},
      {"article_id",restored.text(1)},{"from_apply_run_id",restored.text(2)}, {"to_apply_run_id",restored.text(3)},
      {"restored_at",restored.text(4)},{"backup_path",restored.is_null(5) ? nlohmann::json(nullptr) : nlohmann::json(restored.text(5))}});
  return {{"revisions",revisions},{"restores",restores}};
}

nlohmann::json VaultWriter::restore_preview(const domain::RunId& run) const {
  storage::Database database(checked_state_path(project_root_,config_),storage::OpenMode::read_only);
  database.execute("BEGIN");
  return restore_document(prepare_restore(database,project_root_,config_,run),run);
}

domain::RunId VaultWriter::restore(const domain::RunId& run, const std::string& token) try {
  storage::Database database(checked_state_path(project_root_,config_));
  Transaction transaction(database);
  const auto state = prepare_restore(database,project_root_,config_,run);
  if (token.empty() || token != state.token) throw VaultError(VaultErrorKind::validation_failed,
      "restore requires its exact current --preview token; inspect removals and current user bytes first");
  const auto id = domain::generate_run_id();
  storage::FileOperation files(project_root_,config_,id.value,state.destination,state.before,state.after,state.copies,observer_);
  files.prepare(); files.replace();
  if (observer_) observer_("before_database_publish");
  Statement current(database.native_handle(),
      "UPDATE articles SET current_apply_run_id=?,content_sha256=?,updated_at=? WHERE article_id=?");
  current.bind_text(1,run.value); current.bind_text(2,source_import::sha256_text(state.after));
  current.bind_text(3,utc_now()); current.bind_text(4,state.article_id.value); static_cast<void>(current.step());
  Statement clear(database.native_handle(),"DELETE FROM article_citations WHERE article_id=?");
  clear.bind_text(1,state.article_id.value); static_cast<void>(clear.step());
  Statement citations(database.native_handle(),
      "INSERT INTO article_citations SELECT DISTINCT ?,section_key,block_index,page_id FROM proposal_citations WHERE proposal_id=?");
  citations.bind_text(1,state.article_id.value); citations.bind_text(2,state.proposal_id.value); static_cast<void>(citations.step());
  write_search_entry(database,state.article_id,make_search_entry(state.title,state.aliases,state.after));
  Statement marker(database.native_handle(),
      "INSERT INTO file_operations VALUES (?,'restore',?,?)");
  marker.bind_text(1,id.value); marker.bind_text(2,state.article_id.value); marker.bind_text(3,utc_now()); static_cast<void>(marker.step());
  Statement audit(database.native_handle(),"INSERT INTO restore_runs VALUES (?,?,?,?,?,?,?,?)");
  audit.bind_text(1,id.value); audit.bind_text(2,state.article_id.value);
  if (state.current_run.empty()) audit.bind_null(3); else audit.bind_text(3,state.current_run);
  audit.bind_text(4,run.value);
  if (state.before) audit.bind_text(5,source_import::sha256_text(*state.before)); else audit.bind_null(5);
  audit.bind_text(6,source_import::sha256_text(state.after));
  if (files.backup_path()) audit.bind_text(7,domain::path_to_utf8(*files.backup_path())); else audit.bind_null(7);
  audit.bind_text(8,utc_now()); static_cast<void>(audit.step());
  if (observer_) observer_("after_database_publish");
  if (observer_) observer_("before_database_commit");
  if (read_file(project_root_ / state.destination) != state.after) throw VaultError(VaultErrorKind::unsafe_write,"article changed before restore commit; recover and review again");
  transaction.commit();
  if (observer_) observer_("after_database_commit");
  Transaction cleanup_transaction(database);
  files.finish();
  cleanup_transaction.commit();
  return id;
} catch (...) {
  const auto original = std::current_exception();
  try { storage::Database recovery(checked_state_path(project_root_,config_)); }
  catch (const std::exception& error) {
    throw VaultError(VaultErrorKind::unsafe_write,"restore failed and recovery needs attention: " + std::string(error.what()));
  }
  std::rethrow_exception(original);
}

} // namespace kc::vault
