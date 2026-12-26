#include "kc/review/review_service.hpp"
#include "kc/updates/article_updates.hpp"

#include "kc/import/integrity.hpp"
#include "kc/domain/text.hpp"
#include "kc/domain/path.hpp"

#include "kc/domain/json.hpp"
#include "kc/domain/id.hpp"
#include "kc/import/sha256.hpp"
#include "kc/storage/database.hpp"
#include "kc/storage/concept_identity.hpp"
#include "kc/vault/rendering.hpp"

#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace kc::review {
namespace {

/// RAII wrapper for parameterized review queries.
class Statement {
 public:
  Statement(sqlite3* connection, const std::string_view sql)
      : connection_(connection) {
    const auto query = std::string(sql);
    if (sqlite3_prepare_v2(connection_, query.c_str(), -1, &statement_,
                           nullptr) != SQLITE_OK) {
      throw ReviewError(ReviewErrorKind::state_error,
                        "failed to prepare review state query: " +
                            std::string(sqlite3_errmsg(connection_)));
    }
  }

  ~Statement() { sqlite3_finalize(statement_); }
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;

  void bind_text(const int index, const std::string_view value) {
    if (sqlite3_bind_text(statement_, index, value.data(),
                          static_cast<int>(value.size()),
                          SQLITE_TRANSIENT) != SQLITE_OK) {
      throw ReviewError(ReviewErrorKind::state_error,
                        "failed to bind review state query: " +
                            std::string(sqlite3_errmsg(connection_)));
    }
  }

  void bind_null(const int index) {
    if (sqlite3_bind_null(statement_, index) != SQLITE_OK) {
      throw ReviewError(ReviewErrorKind::state_error,
                        "failed to bind review state query: " +
                            std::string(sqlite3_errmsg(connection_)));
    }
  }

  void bind_integer(const int index, const std::int64_t value) {
    if (sqlite3_bind_int64(statement_, index, value) != SQLITE_OK) {
      throw ReviewError(ReviewErrorKind::state_error,
                        "failed to bind review state query: " +
                            std::string(sqlite3_errmsg(connection_)));
    }
  }

  [[nodiscard]] int step() {
    const auto status = sqlite3_step(statement_);
    if (status != SQLITE_ROW && status != SQLITE_DONE) {
      throw ReviewError(ReviewErrorKind::state_error,
                        "review state query failed: " +
                            std::string(sqlite3_errmsg(connection_)));
    }
    return status;
  }

  [[nodiscard]] std::string text(const int column) const {
    const auto* value = sqlite3_column_text(statement_, column);
    return value == nullptr
               ? std::string{}
               : std::string(reinterpret_cast<const char*>(value),
                             static_cast<std::size_t>(sqlite3_column_bytes(statement_, column)));
  }

  [[nodiscard]] std::int64_t integer(const int column) const {
    return sqlite3_column_int64(statement_, column);
  }

  [[nodiscard]] bool is_null(const int column) const {
    return sqlite3_column_type(statement_, column) == SQLITE_NULL;
  }

 private:
  sqlite3* connection_;
  sqlite3_stmt* statement_{nullptr};
};

/// Keep page correction and its hash/status transition atomic.
class Transaction {
 public:
  explicit Transaction(storage::Database& database) : database_(database) {
    database_.execute("BEGIN IMMEDIATE;");
  }

  ~Transaction() {
    if (!committed_) {
      try {
        database_.execute("ROLLBACK;");
      } catch (...) {
        // Preserve the primary review error.
      }
    }
  }

  Transaction(const Transaction&) = delete;
  Transaction& operator=(const Transaction&) = delete;

  void commit() {
    database_.execute("COMMIT;");
    committed_ = true;
  }

 private:
  storage::Database& database_;
  bool committed_{false};
};

struct SourceRecord {
  domain::SourceId source_id;
  domain::SourceVersionId version_id;
  std::string display_name;
  domain::SourceKind source_kind{domain::SourceKind::text};
  std::filesystem::path stored_path;
  std::string sha256;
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

bool is_safe_relative(const std::filesystem::path& path) {
  if (path.empty() || path.is_absolute()) {
    return false;
  }
  return std::ranges::none_of(path, [](const auto& component) {
    return component == "..";
  });
}

/// Resolve containment again for services reused after directories change.
std::filesystem::path checked_state_path(const std::filesystem::path& root,
                                         const domain::ProjectConfig& config) {
  try {
    domain::validate_project_paths(root, config);
  } catch (const std::invalid_argument& error) {
    throw ReviewError(ReviewErrorKind::invalid_project, error.what());
  }
  return root / config.paths.state;
}

domain::ProjectConfig read_config(const std::filesystem::path& root) {
  if (!domain::is_within(root, root / "kc.json")) {
    throw ReviewError(ReviewErrorKind::invalid_project, "configuration escapes project root");
  }
  std::ifstream input(root / "kc.json");
  if (!input) {
    throw ReviewError(ReviewErrorKind::invalid_project,
                      "no readable kc.json at project root");
  }

  try {
    nlohmann::json document;
    input >> document;
    const auto parsed = domain::parse_project_config(document);
    if (!parsed) {
      const auto detail = parsed.issues.empty()
                              ? "unknown validation error"
                              : parsed.issues.front().message;
      throw ReviewError(ReviewErrorKind::invalid_project,
                        "invalid project configuration: " + detail);
    }
    try {
      domain::validate_project_paths(root, *parsed.value);
    } catch (const std::invalid_argument& error) {
      throw ReviewError(ReviewErrorKind::invalid_project, error.what());
    }
    return *parsed.value;
  } catch (const nlohmann::json::exception&) {
    throw ReviewError(ReviewErrorKind::invalid_project,
                      "project configuration is not valid JSON");
  }
}

domain::SourceKind parse_source_kind(const std::string_view value) {
  if (value == "pdf") {
    return domain::SourceKind::pdf;
  }
  if (value == "markdown") {
    return domain::SourceKind::markdown;
  }
  if (value == "text") {
    return domain::SourceKind::text;
  }
  throw ReviewError(ReviewErrorKind::state_error,
                    "project database contains an unknown source kind");
}

domain::TextStatus parse_text_status(const std::string_view value) {
  if (value == "native") {
    return domain::TextStatus::native;
  }
  if (value == "ocr_unreviewed") {
    return domain::TextStatus::ocr_unreviewed;
  }
  if (value == "reviewed") {
    return domain::TextStatus::reviewed;
  }
  if (value == "failed") {
    return domain::TextStatus::failed;
  }
  if (value == "blank") {
    return domain::TextStatus::blank;
  }
  throw ReviewError(ReviewErrorKind::state_error,
                    "project database contains an unknown extraction status");
}

domain::ProposalOperation parse_operation(const std::string_view value) {
  if (value == "create_article") {
    return domain::ProposalOperation::create_article;
  }
  if (value == "update_article") {
    return domain::ProposalOperation::update_article;
  }
  throw ReviewError(ReviewErrorKind::state_error,
                    "project database contains an unknown proposal operation");
}

domain::ProposalStatus parse_proposal_status(const std::string_view value) {
  if (value == "pending") {
    return domain::ProposalStatus::pending;
  }
  if (value == "approved") {
    return domain::ProposalStatus::approved;
  }
  if (value == "rejected") {
    return domain::ProposalStatus::rejected;
  }
  if (value == "applied") {
    return domain::ProposalStatus::applied;
  }
  if (value == "superseded") {
    return domain::ProposalStatus::superseded;
  }
  throw ReviewError(ReviewErrorKind::state_error,
                    "project database contains an unknown proposal status");
}

SourceRecord find_latest_source(sqlite3* connection,
                                const domain::SourceId& source_id) {
  Statement statement(
      connection,
      "SELECT s.source_id, v.source_version_id, s.display_name, "
      "s.source_kind, v.stored_path, v.sha256 FROM sources s JOIN source_versions v "
      "ON v.source_id = s.source_id WHERE s.source_id = ? "
      "AND s.archived_at IS NULL ORDER BY v.rowid DESC LIMIT 1");
  statement.bind_text(1, source_id.value);
  if (statement.step() != SQLITE_ROW) {
    throw ReviewError(ReviewErrorKind::source_not_found,
                      "source does not exist, is archived, or has no version: " +
                          source_id.value);
  }
  return {.source_id = {statement.text(0)},
          .version_id = {statement.text(1)},
          .display_name = statement.text(2),
          .source_kind = parse_source_kind(statement.text(3)),
          .stored_path = domain::path_from_utf8(statement.text(4)),
          .sha256 = statement.text(5)};
}

domain::ArticleProposal parse_payload(const std::string& payload) {
  try {
    const auto parsed =
        domain::parse_article_proposal(nlohmann::json::parse(payload));
    if (!parsed) {
      const auto detail = parsed.issues.empty()
                              ? "unknown validation error"
                              : parsed.issues.front().path + ": " +
                                    parsed.issues.front().message;
      throw ReviewError(ReviewErrorKind::state_error,
                        "stored proposal is invalid: " + detail);
    }
    return *parsed.value;
  } catch (const nlohmann::json::exception&) {
    throw ReviewError(ReviewErrorKind::state_error,
                      "stored proposal payload is not valid JSON");
  }
}

ProposalSummary summary_from_row(Statement& statement,
                                 const domain::ArticleProposal& proposal) {
  ProposalSummary summary{
      .proposal_id = {statement.text(0)},
      .operation = parse_operation(statement.text(2)),
      .status = parse_proposal_status(statement.text(3)),
      .title = proposal.article.title,
      .created_at = statement.text(4)};
  if (!statement.is_null(1)) {
    summary.article_id = domain::ArticleId{statement.text(1)};
  }
  if (!statement.is_null(5)) {
    summary.reviewed_at = statement.text(5);
  }
  if (!statement.is_null(6)) {
    summary.review_reason = statement.text(6);
  }
  if (summary.operation != proposal.operation) {
    throw ReviewError(ReviewErrorKind::state_error,
                      "proposal payload operation does not match review state");
  }
  return summary;
}

bool has_visible_text(const std::string_view text) {
  return std::ranges::any_of(text, [](const char character) {
    return !std::isspace(static_cast<unsigned char>(character));
  });
}

/// Shared by preview and submission so a previewed correction cannot be
/// rejected later for a reason the preview did not report.
void validate_correction_text(const std::string_view text) {
  if (!domain::is_valid_source_text(text) || !has_visible_text(text)) {
    throw ReviewError(ReviewErrorKind::invalid_input,
                      "corrected page text must be visible UTF-8 without embedded NULs");
  }
}

/// Reject malformed expectations up front. Otherwise a mistyped hash would be
/// reported as a changed page, which sends the reviewer to the wrong fix.
void validate_expected_hash(const std::optional<std::string>& expected) {
  if (expected && (expected->size() != 64U ||
                   !std::ranges::all_of(*expected, [](const char character) {
                     return (character >= '0' && character <= '9') ||
                            (character >= 'a' && character <= 'f');
                   }))) {
    throw ReviewError(ReviewErrorKind::invalid_input,
                      "expected text SHA-256 must be 64 lowercase hexadecimal characters");
  }
}

/// Count proposal citations and captured model context that freeze a page.
std::int64_t page_reference_count(sqlite3* connection, const domain::PageId& page_id) {
  Statement references(connection,
      "SELECT (SELECT COUNT(*) FROM proposal_citations WHERE page_id = ?1) + "
      "(SELECT COUNT(*) FROM proposal_evidence WHERE page_id = ?1)");
  references.bind_text(1, page_id.value);
  static_cast<void>(references.step());
  return references.integer(0);
}

}  // namespace

ReviewService::ReviewService(std::filesystem::path project_root)
    : project_root_(std::filesystem::absolute(std::move(project_root))
                        .lexically_normal()),
      config_(read_config(project_root_)) {
  if (!std::filesystem::is_regular_file(checked_state_path(project_root_, config_))) {
    throw ReviewError(
        ReviewErrorKind::invalid_project,
        "project state database does not exist; run 'kc init' first");
  }
}

ExtractionReview ReviewService::review_extraction(
    const domain::SourceId& source_id) const {
  source_import::RetainedFiles files;
  return review_extraction(source_id, files);
}

ExtractionReview ReviewService::review_extraction(
    const domain::SourceId& source_id, source_import::RetainedFiles& files) const {
  static_cast<void>(read_config(project_root_));
  try {
    storage::Database database(checked_state_path(project_root_, config_));
    const auto source = find_latest_source(database.native_handle(), source_id);
    try {
      files.verify(project_root_ / config_.paths.sources,
          project_root_ / source.stored_path, source.sha256);
    } catch (const std::exception& error) {
      throw ReviewError(ReviewErrorKind::invalid_state, error.what());
    }
    Statement statement(
        database.native_handle(),
        "SELECT page_id, page_number, image_path, text, text_status, text_sha256, image_sha256, "
        "extraction_method, require_review "
        "FROM source_pages WHERE source_version_id = ? AND is_current = 1 ORDER BY page_number");
    statement.bind_text(1, source.version_id.value);

    ExtractionReview result{.source_id = source.source_id,
                            .source_version_id = source.version_id,
                            .display_name = source.display_name,
                            .source_kind = source.source_kind};
    while (statement.step() == SQLITE_ROW) {
      ExtractionReviewPage page{
          .page_id = {statement.text(0)},
          .page_number = static_cast<std::uint32_t>(statement.integer(1)),
          .text = statement.text(3),
          .text_status = parse_text_status(statement.text(4)),
          .extraction_method = domain::parse_extraction_method(statement.text(7)),
          .require_review = statement.integer(8) != 0};
      if (!statement.is_null(2)) {
        page.image_path = domain::path_from_utf8(statement.text(2));
        if (!statement.is_null(6)) page.image_sha256 = statement.text(6);
        if (!is_safe_relative(*page.image_path)) {
          throw ReviewError(
              ReviewErrorKind::state_error,
              "project database contains an unsafe rendered page path");
        }
      }
      try {
        if (!domain::is_valid_source_text(page.text) ||
            source_import::sha256_text(page.text) != statement.text(5)) {
          throw std::invalid_argument("review page has invalid encoding or text SHA-256");
        }
        if (page.image_path) {
          files.verify(project_root_ / config_.paths.cache,
              project_root_ / *page.image_path, statement.text(6));
        }
      } catch (const std::exception& error) {
        throw ReviewError(ReviewErrorKind::invalid_state, error.what());
      }
      result.pages.push_back(std::move(page));
    }
    if (result.pages.empty()) {
      throw ReviewError(
          ReviewErrorKind::invalid_state,
          "source has no extracted pages; run 'kc extract' before review");
    }
    return result;
  } catch (const ReviewError&) {
    throw;
  } catch (const storage::StorageError& error) {
    throw ReviewError(ReviewErrorKind::state_error,
                      "could not read extraction review state: " +
                          std::string(error.what()));
  }
}

bool ReviewService::still_pending(const domain::SourceId& source_id, const ExtractionReviewPage& page) const {
  try {
    storage::Database database(checked_state_path(project_root_, config_), storage::OpenMode::read_only, false);
    const auto source = find_latest_source(database.native_handle(), source_id);
    Statement current(database.native_handle(),
                      "SELECT text_status FROM source_pages WHERE source_version_id = ? "
                      "AND page_id = ? AND is_current = 1");
    current.bind_text(1, source.version_id.value);
    current.bind_text(2, page.page_id.value);
    if (current.step() != SQLITE_ROW) return false;
    return current.text(0) != "reviewed" && current.text(0) != "blank";
  } catch (const storage::StorageError& error) {
    throw ReviewError(ReviewErrorKind::state_error, error.what());
  }
}

PageCorrectionResult ReviewService::correct_page_text(
    const domain::SourceId& source_id, const std::uint32_t page_number,
    std::string corrected_text, const std::optional<domain::PageId>& expected_page_id,
    const std::optional<std::string>& expected_text_sha256) const {
  if (page_number == 0U) {
    throw ReviewError(ReviewErrorKind::invalid_input,
                      "page number must be at least 1");
  }
  source_import::RetainedFiles files;
  return store_page_text(source_id, page_number, corrected_text, domain::TextStatus::reviewed,
                         expected_page_id, expected_text_sha256, files);
}

PageCorrectionResult ReviewService::mark_page_blank(
    const domain::SourceId& source_id, const std::uint32_t page_number,
    const domain::PageId& expected_page_id, const std::string& expected_text_sha256) const {
  source_import::RetainedFiles files;
  return store_page_text(source_id, page_number, "", domain::TextStatus::blank, expected_page_id,
                         expected_text_sha256, files);
}

PageCorrectionResult ReviewService::store_page_text(
    const domain::SourceId& source_id, const std::uint32_t page_number,
    const std::string& text, const domain::TextStatus status,
    const std::optional<domain::PageId>& expected_page_id,
    const std::optional<std::string>& expected_text_sha256, source_import::RetainedFiles& files,
    const bool pending_only) const {
  if (status == domain::TextStatus::reviewed) validate_correction_text(text);
  validate_expected_hash(expected_text_sha256);

  static_cast<void>(read_config(project_root_));
  try {
    storage::Database database(checked_state_path(project_root_, config_));
    Transaction transaction(database);
    const auto source = find_latest_source(database.native_handle(), source_id);
    try {
      files.verify(project_root_ / config_.paths.sources,
          project_root_ / source.stored_path, source.sha256);
    } catch (const std::exception& error) {
      throw ReviewError(ReviewErrorKind::invalid_state, error.what());
    }
    Statement page(
        database.native_handle(),
        "SELECT page_id,text_sha256,text_status FROM source_pages WHERE source_version_id = ? "
        "AND page_number = ? AND is_current = 1");
    page.bind_text(1, source.version_id.value);
    page.bind_integer(2, static_cast<std::int64_t>(page_number));
    if (page.step() != SQLITE_ROW) {
      throw ReviewError(ReviewErrorKind::page_not_found,
                        "source version has no extracted page " +
                            std::to_string(page_number));
    }
    const domain::PageId page_id{page.text(0)};
    // A concurrent review can accept the draft without changing its hash or ID.
    if (pending_only && (page.text(2) == "reviewed" || page.text(2) == "blank")) {
      throw ReviewError(ReviewErrorKind::invalid_state, "page was checked during batch review");
    }
    if ((expected_page_id && *expected_page_id != page_id) ||
        (expected_text_sha256 && *expected_text_sha256 != page.text(1))) {
      throw ReviewError(ReviewErrorKind::invalid_state, "page changed during review; inspect it again");
    }

    if (page.text(2) == domain::to_string(status) && page.text(1) == source_import::sha256_text(text)) {
      transaction.commit();
      return {.source_id = source.source_id, .source_version_id = source.version_id,
              .page_id = page_id, .page_number = page_number, .text_sha256 = page.text(1)};
    }
    // Historical offsets and text remain unchanged, even for rejected work.
    // Referenced pages get a new current identity; uncited pages can still be
    // corrected in place, with a monotonic revision to invalidate in-flight work.
    auto corrected_page_id = page_id;
    if (page_reference_count(database.native_handle(), page_id) != 0) {
      corrected_page_id = domain::generate_page_id();
      Statement retire(database.native_handle(), "UPDATE source_pages SET is_current = 0 WHERE page_id = ?");
      retire.bind_text(1, page_id.value);
      static_cast<void>(retire.step());
      Statement copy(database.native_handle(),
          "INSERT INTO source_pages(page_id,source_version_id,page_number,image_path,text,text_status,"
          "text_sha256,image_sha256,evidence_revision,supersedes_page_id,extraction_method,require_review,force_ocr) "
          "SELECT ?,source_version_id,page_number,image_path,text,text_status,text_sha256,image_sha256,"
          "evidence_revision,page_id,extraction_method,require_review,force_ocr FROM source_pages WHERE page_id = ?");
      copy.bind_text(1, corrected_page_id.value);
      copy.bind_text(2, page_id.value);
      static_cast<void>(copy.step());
    }

    const auto hash = source_import::sha256_text(text);
    Statement update(
        database.native_handle(),
        "UPDATE source_pages SET text = ?, text_status = ?, "
        "evidence_revision = evidence_revision + 1, text_sha256 = ? WHERE page_id = ? AND source_version_id = ?");
    update.bind_text(1, text);
    update.bind_text(2, domain::to_string(status));
    update.bind_text(3, hash);
    update.bind_text(4, corrected_page_id.value);
    update.bind_text(5, source.version_id.value);
    static_cast<void>(update.step());
    if (sqlite3_changes(database.native_handle()) != 1) {
      throw ReviewError(ReviewErrorKind::state_error,
                        "page disappeared while applying correction");
    }
    transaction.commit();
    return {.source_id = source.source_id,
            .source_version_id = source.version_id,
            .page_id = corrected_page_id,
            .previous_page_id = corrected_page_id == page_id ? std::nullopt : std::optional<domain::PageId>{page_id},
            .page_number = page_number,
            .text_sha256 = hash};
  } catch (const ReviewError&) {
    throw;
  } catch (const storage::StorageError& error) {
    throw ReviewError(ReviewErrorKind::state_error,
                      "could not update extraction review state: " +
                          std::string(error.what()));
  }
}

std::vector<ProposalSummary> ReviewService::list_proposals(
    const std::optional<domain::ProposalStatus> status) const {
  static_cast<void>(read_config(project_root_));
  try {
    storage::Database database(checked_state_path(project_root_, config_));
    Statement statement(
        database.native_handle(),
        status ? "SELECT proposal_id, article_id, operation, status, "
                 "created_at, reviewed_at, review_reason, payload_json "
                 "FROM proposals WHERE status = ? ORDER BY created_at DESC, "
                 "proposal_id DESC"
               : "SELECT proposal_id, article_id, operation, status, "
                 "created_at, reviewed_at, review_reason, payload_json "
                 "FROM proposals ORDER BY created_at DESC, proposal_id DESC");
    if (status) {
      statement.bind_text(1, domain::to_string(*status));
    }

    std::vector<ProposalSummary> result;
    while (statement.step() == SQLITE_ROW) {
      const auto proposal = parse_payload(statement.text(7));
      result.push_back(summary_from_row(statement, proposal));
    }
    return result;
  } catch (const ReviewError&) {
    throw;
  } catch (const storage::StorageError& error) {
    throw ReviewError(ReviewErrorKind::state_error,
                      "could not list proposal review state: " +
                          std::string(error.what()));
  }
}

ProposalReview ReviewService::review_proposal(
    const domain::ProposalId& proposal_id, const vault::ApplyOptions& options) const {
  source_import::RetainedFiles files;
  return review_proposal(proposal_id, options, files);
}

ProposalReview ReviewService::review_proposal(
    const domain::ProposalId& proposal_id, const vault::ApplyOptions& options,
    source_import::RetainedFiles& files) const {
  static_cast<void>(read_config(project_root_));
  try {
    storage::Database database(checked_state_path(project_root_, config_));
    Statement proposal_row(
        database.native_handle(),
        "SELECT proposal_id, article_id, operation, status, created_at, "
        "reviewed_at, review_reason, payload_json FROM proposals "
        "WHERE proposal_id = ?");
    proposal_row.bind_text(1, proposal_id.value);
    if (proposal_row.step() != SQLITE_ROW) {
      throw ReviewError(ReviewErrorKind::proposal_not_found,
                        "proposal does not exist: " + proposal_id.value);
    }
    auto proposal = parse_payload(proposal_row.text(7));
    if (proposal_row.text(3) == "pending" || proposal_row.text(3) == "approved") {
      if (proposal.article.article_id.value_or(domain::ArticleId{}).value !=
          proposal_row.text(1)) {
        throw ReviewError(ReviewErrorKind::state_error,
                          "proposal article IDs do not match");
      }
      proposal.article = storage::resolve_proposal_identity(
          database.native_handle(), proposal);
    }
    ProposalReview result{
        .summary = summary_from_row(proposal_row, proposal),
        .proposal = std::move(proposal)};

    try {
      result.update_changes = updates::review_changes(database.native_handle(), proposal_id, result.proposal);
    } catch (const std::invalid_argument& error) {
      throw ReviewError(ReviewErrorKind::invalid_state, error.what());
    }
    Statement citations(
        database.native_handle(),
        "SELECT pc.section_key, pc.block_index, pc.page_id, pc.start_char, "
        "pc.end_char, pc.quote, s.source_id, s.display_name, s.source_kind, "
        "v.source_version_id, p.page_number, p.image_path, p.text, "
        "p.text_status, p.text_sha256, p.image_sha256, v.stored_path, v.sha256 FROM proposal_citations pc "
        "JOIN source_pages p ON p.page_id = pc.page_id "
        "JOIN source_versions v ON v.source_version_id = p.source_version_id "
        "JOIN sources s ON s.source_id = v.source_id "
        "WHERE pc.proposal_id = ? ORDER BY pc.section_key, pc.block_index, "
        "pc.page_id, pc.start_char");
    citations.bind_text(1, proposal_id.value);
    while (citations.step() == SQLITE_ROW) {
      CitationEvidence evidence{
          .section_key = citations.text(0),
          .block_index = static_cast<std::size_t>(citations.integer(1)),
          .citation = {.page_id = {citations.text(2)},
                       .start_char =
                           static_cast<std::size_t>(citations.integer(3)),
                       .end_char =
                           static_cast<std::size_t>(citations.integer(4)),
                       .quote = citations.text(5)},
          .source_id = {citations.text(6)},
          .source_name = citations.text(7),
          .source_kind = parse_source_kind(citations.text(8)),
          .source_version_id = {citations.text(9)},
          .page_number =
              static_cast<std::uint32_t>(citations.integer(10)),
          .extracted_text = citations.text(12),
          .text_status = parse_text_status(citations.text(13))};
      try {
        if (!domain::is_valid_source_text(evidence.extracted_text) ||
            source_import::sha256_text(evidence.extracted_text) != citations.text(14)) {
          throw std::invalid_argument("citation page text failed integrity validation");
        }
        files.verify(project_root_ / config_.paths.sources,
            project_root_ / domain::path_from_utf8(citations.text(16)), citations.text(17));
        if (!citations.is_null(11)) {
          files.verify(project_root_ / config_.paths.cache,
              project_root_ / domain::path_from_utf8(citations.text(11)), citations.text(15));
        }
      } catch (const std::exception& error) {
        throw ReviewError(ReviewErrorKind::invalid_state, error.what());
      }
      if (!citations.is_null(11)) {
        evidence.image_path = domain::path_from_utf8(citations.text(11));
        if (!is_safe_relative(*evidence.image_path)) {
          throw ReviewError(
              ReviewErrorKind::state_error,
              "proposal citation contains an unsafe rendered page path");
        }
      }
      if (evidence.citation.start_char >= evidence.citation.end_char ||
          evidence.citation.end_char > evidence.extracted_text.size()) {
        throw ReviewError(ReviewErrorKind::state_error,
                          "proposal citation offsets no longer fit page text");
      }
      const auto cited_text = evidence.extracted_text.substr(
          evidence.citation.start_char,
          evidence.citation.end_char - evidence.citation.start_char);
      if (!domain::matches_stored_quote(cited_text, evidence.citation.quote)) {
        throw ReviewError(
            ReviewErrorKind::state_error,
            "proposal citation quote no longer matches extracted page text");
      }
      result.citation_evidence.push_back(std::move(evidence));
    }
    if (result.citation_evidence.empty()) {
      throw ReviewError(ReviewErrorKind::state_error,
                        "proposal has no normalized citation evidence");
    }
    result.preview = vault::PreviewService(project_root_).preview(proposal_id, options, files);
    return result;
  } catch (const ReviewError&) {
    throw;
  } catch (const storage::StorageError& error) {
    throw ReviewError(ReviewErrorKind::state_error,
                      "could not read proposal review state: " +
                          std::string(error.what()));
  }
}

void ReviewService::reject_proposal(
    const domain::ProposalId& proposal_id,
    std::optional<std::string> reason) const {
  if (reason && reason->size() > 4096U) {
    throw ReviewError(ReviewErrorKind::invalid_input,
                      "rejection reason must be at most 4096 bytes");
  }
  if (reason && !has_visible_text(*reason)) {
    throw ReviewError(ReviewErrorKind::invalid_input,
                      "rejection reason must contain visible text");
  }

  static_cast<void>(read_config(project_root_));
  try {
    storage::Database database(checked_state_path(project_root_, config_));
    Transaction transaction(database);
    Statement exists(database.native_handle(),
                     "SELECT status FROM proposals WHERE proposal_id = ?");
    exists.bind_text(1, proposal_id.value);
    if (exists.step() != SQLITE_ROW) {
      throw ReviewError(ReviewErrorKind::proposal_not_found,
                        "proposal does not exist: " + proposal_id.value);
    }
    if (exists.text(0) != "pending" && exists.text(0) != "approved") {
      throw ReviewError(ReviewErrorKind::invalid_state,
                        "only pending or unused approved work can be rejected");
    }

    Statement update(
        database.native_handle(),
        "UPDATE proposals SET status = 'rejected', reviewed_at = ?, "
        "review_reason = ? WHERE proposal_id = ? AND status IN ('pending','approved')");
    update.bind_text(1, utc_now());
    if (reason) {
      update.bind_text(2, *reason);
    } else {
      update.bind_null(2);
    }
    update.bind_text(3, proposal_id.value);
    static_cast<void>(update.step());
    if (sqlite3_changes(database.native_handle()) != 1) {
      throw ReviewError(ReviewErrorKind::invalid_state,
                        "proposal is no longer pending or approved");
    }
    Statement clear(database.native_handle(), "DELETE FROM proposal_approvals WHERE proposal_id = ?");
    clear.bind_text(1, proposal_id.value);
    static_cast<void>(clear.step());
    transaction.commit();
  } catch (const ReviewError&) {
    throw;
  } catch (const storage::StorageError& error) {
    throw ReviewError(ReviewErrorKind::state_error,
                      "could not reject proposal: " +
                          std::string(error.what()));
  }
}

PageCorrectionPreview ReviewService::preview_page_correction(
    const domain::SourceId& source_id, const std::uint32_t page_number,
    const std::string& corrected_text,
    const std::optional<std::string>& expected_text_sha256) const {
  if (page_number == 0U) {
    throw ReviewError(ReviewErrorKind::invalid_input, "page number must be at least 1");
  }
  validate_correction_text(corrected_text);
  validate_expected_hash(expected_text_sha256);

  // review_extraction verifies the retained source, text hash, and image hash,
  // so the preview pairs the diff with the same evidence a submission targets.
  auto review = review_extraction(source_id);
  const auto page = std::ranges::find_if(review.pages, [&](const auto& item) {
    return item.page_number == page_number;
  });
  if (page == review.pages.end()) {
    throw ReviewError(ReviewErrorKind::page_not_found,
                      "source version has no extracted page " + std::to_string(page_number));
  }
  const auto draft_hash = source_import::sha256_text(page->text);
  if (expected_text_sha256 && *expected_text_sha256 != draft_hash) {
    throw ReviewError(ReviewErrorKind::invalid_state, "page changed during review; inspect it again");
  }

  std::int64_t references = 0;
  try {
    // Read-only: a preview must never reconcile, migrate, or lock for writing.
    storage::Database database(checked_state_path(project_root_, config_),
                               storage::OpenMode::read_only, false);
    references = page_reference_count(database.native_handle(), page->page_id);
  } catch (const storage::StorageError& error) {
    throw ReviewError(ReviewErrorKind::state_error,
                      "could not read extraction review state: " + std::string(error.what()));
  }

  const auto label = "page-" + std::to_string(page_number) + ".txt";
  PageCorrectionPreview result{
      .page = std::move(*page),
      .draft_text_sha256 = draft_hash,
      .corrected_text_sha256 = source_import::sha256_text(corrected_text),
      .creates_new_page_identity = references != 0};
  result.unchanged = result.page.text == corrected_text;
  result.diff = vault::rendered_diff(result.page.text, corrected_text, label);
  result.compile_eligible_now =
      result.page.text_status != domain::TextStatus::failed && !result.page.text.empty() &&
      !domain::needs_extraction_review(result.page.text_status, result.page.require_review);
  // An unchanged submission of already reviewed text is a no-op, so it keeps
  // the current identity even when the page is referenced.
  if (result.unchanged && result.page.text_status == domain::TextStatus::reviewed) {
    result.creates_new_page_identity = false;
  }
  return result;
}

PageCorrectionResult ReviewService::accept_page_text(
    const domain::SourceId& source_id, const std::uint32_t page_number,
    const std::optional<std::string>& expected_text_sha256) const {
  validate_expected_hash(expected_text_sha256);
  // Accept only the current text actually inspected. The expected page ID/hash
  // passed to correction prevents a concurrent correction from being accepted.
  source_import::RetainedFiles files;
  const auto review = review_extraction(source_id, files);
  const auto page = std::ranges::find_if(review.pages, [&](const auto& item) { return item.page_number == page_number; });
  if (page == review.pages.end()) throw ReviewError(ReviewErrorKind::page_not_found, "page not found");
  if (page->text_status == domain::TextStatus::failed) {
    throw ReviewError(ReviewErrorKind::invalid_state, "failed extraction must be corrected before acceptance");
  }
  if (page->text_status == domain::TextStatus::blank) {
    throw ReviewError(ReviewErrorKind::invalid_state, "page is blank, so there is no text to accept");
  }
  const auto inspected_hash = source_import::sha256_text(page->text);
  // A draft exported earlier may differ from the current page if extraction
  // ran again in between; never accept text the reviewer did not see.
  if (expected_text_sha256 && *expected_text_sha256 != inspected_hash) {
    throw ReviewError(ReviewErrorKind::invalid_state, "page changed during review; inspect it again");
  }
  return store_page_text(source_id, page_number, page->text, domain::TextStatus::reviewed,
                         page->page_id, inspected_hash, files);
}

void ReviewService::revoke_approval(const domain::ProposalId& proposal_id) const {
  storage::Database database(checked_state_path(project_root_, config_));
  Transaction transaction(database);
  Statement update(database.native_handle(),
      "UPDATE proposals SET status='pending',reviewed_at=NULL,review_reason=NULL WHERE proposal_id=? AND status='approved'");
  update.bind_text(1, proposal_id.value);
  static_cast<void>(update.step());
  if (sqlite3_changes(database.native_handle()) != 1) {
    throw ReviewError(ReviewErrorKind::invalid_state, "only an unused approval can be revoked");
  }
  Statement clear(database.native_handle(), "DELETE FROM proposal_approvals WHERE proposal_id = ?");
  clear.bind_text(1, proposal_id.value);
  static_cast<void>(clear.step());
  transaction.commit();
}

std::filesystem::path ReviewService::page_image(const domain::SourceId& source_id,
                                               const std::uint32_t page_number) const {
  const auto review = review_extraction(source_id);
  const auto page = std::ranges::find_if(review.pages, [&](const auto& item) { return item.page_number == page_number; });
  if (page == review.pages.end()) throw ReviewError(ReviewErrorKind::page_not_found, "page not found");
  if (!page->image_path) throw ReviewError(ReviewErrorKind::invalid_state, "page has no rendered image");
  return std::filesystem::absolute(project_root_ / *page->image_path);
}

std::filesystem::path ReviewService::open_page_image(const domain::SourceId& source_id,
    const std::uint32_t page_number, extraction::CommandRunner& runner) const {
  const auto review = review_extraction(source_id);
  const auto page = std::ranges::find_if(review.pages, [&](const auto& item) { return item.page_number == page_number; });
  if (page == review.pages.end()) throw ReviewError(ReviewErrorKind::page_not_found, "page not found");
  return open_page_image(*page, runner);
}

std::filesystem::path ReviewService::open_page_image(const ExtractionReviewPage& snapshot,
    extraction::CommandRunner& runner) const {
  if (!snapshot.image_path || !snapshot.image_sha256) {
    throw ReviewError(ReviewErrorKind::invalid_state,"page has no verified rendered image");
  }
  const auto image = std::filesystem::absolute(project_root_ / *snapshot.image_path);
  try {
    source_import::verify_retained_file(project_root_ / config_.paths.cache, image, *snapshot.image_sha256);
  } catch (const std::exception& error) {
    throw ReviewError(ReviewErrorKind::invalid_state,error.what());
  }
#if defined(__APPLE__)
  const std::string executable = "/usr/bin/open";
  const std::vector<std::string> arguments{"--", domain::path_to_utf8(image)};
#elif defined(_WIN32)
  const std::string executable = "explorer.exe";
  const std::vector<std::string> arguments{domain::path_to_utf8(image)};
#else
  const std::string executable = "xdg-open";
  const std::vector<std::string> arguments{domain::path_to_utf8(image)};
#endif
  try {
    if (runner.run(executable, arguments) == 0) return image;
  } catch (const extraction::AdapterError&) {
    // Keep the actionable verified path without relaying untrusted stderr.
  }
  throw ReviewError(ReviewErrorKind::invalid_state,
      "default image viewer could not open the page; image: " + domain::path_to_utf8(image));
}

}  // namespace kc::review
