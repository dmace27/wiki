#include "kc/compiler/compiler.hpp"
#include "kc/updates/article_updates.hpp"

#include "kc/import/integrity.hpp"
#include "kc/domain/path.hpp"

#include "kc/domain/id.hpp"
#include "kc/domain/concept.hpp"
#include "kc/domain/json.hpp"
#include "kc/import/sha256.hpp"
#include "kc/models/concept_links.hpp"
#include "kc/models/model_runner.hpp"
#include "kc/models/proposal_validator.hpp"
#include "kc/storage/database.hpp"
#include "kc/storage/concept_identity.hpp"

#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iterator>
#include <iomanip>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace kc::compiler {
namespace {

/// Small RAII wrapper used for the compiler's parameterized SQLite queries.
class Statement {
 public:
  Statement(sqlite3* connection, const std::string_view sql)
      : connection_(connection) {
    const auto query = std::string(sql);
    if (sqlite3_prepare_v2(connection_, query.c_str(), -1, &statement_,
                           nullptr) != SQLITE_OK) {
      throw CompilerError(
          CompilerErrorKind::state_error,
          "failed to prepare compiler state query: " +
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
      throw CompilerError(
          CompilerErrorKind::state_error,
          "failed to bind compiler state query: " +
              std::string(sqlite3_errmsg(connection_)));
    }
  }

  void bind_integer(const int index, const std::int64_t value) {
    if (sqlite3_bind_int64(statement_, index, value) != SQLITE_OK) {
      throw CompilerError(
          CompilerErrorKind::state_error,
          "failed to bind compiler state query: " +
              std::string(sqlite3_errmsg(connection_)));
    }
  }

  void bind_null(const int index) {
    if (sqlite3_bind_null(statement_, index) != SQLITE_OK) {
      throw CompilerError(
          CompilerErrorKind::state_error,
          "failed to bind compiler state query: " +
              std::string(sqlite3_errmsg(connection_)));
    }
  }

  [[nodiscard]] int step() {
    const auto status = sqlite3_step(statement_);
    if (status != SQLITE_ROW && status != SQLITE_DONE) {
      throw CompilerError(
          CompilerErrorKind::state_error,
          "compiler state query failed: " +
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

/// Roll back an unfinished transaction on every exception path.
class Transaction {
 public:
  explicit Transaction(storage::Database& database) : database_(database) {
    database_.execute("BEGIN IMMEDIATE;");
  }

  ~Transaction() {
    if (!committed_) {
      try {
        database_.execute("ROLLBACK;");
      } catch (const storage::StorageError&) {
        // Preserve the original exception; rollback is best-effort here.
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

/// Hold one SQLite read snapshot across several queries. Ends with ROLLBACK:
/// it only ever reads.
class ReadSnapshot {
 public:
  explicit ReadSnapshot(storage::Database& database) : database_(database) {
    database_.execute("BEGIN;");
  }
  ~ReadSnapshot() {
    try {
      database_.execute("ROLLBACK;");
    } catch (const storage::StorageError&) {
      // Nothing was written; the connection closes right after.
    }
  }
  ReadSnapshot(const ReadSnapshot&) = delete;
  ReadSnapshot& operator=(const ReadSnapshot&) = delete;

 private:
  storage::Database& database_;
};

/// The message for a concept list whose source has moved on.
std::string stale_list_message(const domain::SourceId& source_id,
                               const domain::SourceVersionId& pinned,
                               const domain::SourceVersionId& latest) {
  return source_id.value + " now has version " + latest.value +
         ", but the concept list was made from " + pinned.value +
         "; its page numbers may not match. No proposal was created from the new version. "
         "Run 'kc concepts " + source_id.value + "' again";
}

/// Persist and compare all generation inputs, including uncited context.
/// Revision prevents an A -> B -> A edit from appearing unchanged.
nlohmann::json evidence_snapshot(const Statement& row) {
  return {{"page_id", row.text(0)}, {"version_id", row.text(1)},
          {"page_number", row.integer(2)}, {"image_path", row.text(3)},
          {"text", row.text(4)}, {"status", row.text(5)},
          {"source_id", row.text(6)}, {"source_name", row.text(7)},
          {"revision", row.integer(8)}, {"text_sha256", row.text(9)},
          {"image_sha256", row.text(10)}, {"stored_path", row.text(11)},
          {"source_sha256", row.text(12)}, {"extraction_method", row.text(13)},
          {"require_review", row.integer(14)}};
}

struct CandidatePage {
  domain::ExtractedPage page;
  std::string source_id;
  std::string source_name;
  std::string normalized_source_name;
  std::size_t relevance_score{0};
  nlohmann::json evidence;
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

domain::ProjectConfig read_config(const std::filesystem::path& root) {
  if (!domain::is_within(root, root / "kc.json")) {
    throw CompilerError(CompilerErrorKind::invalid_project, "configuration escapes project root");
  }
  std::ifstream input(root / "kc.json");
  if (!input) {
    throw CompilerError(CompilerErrorKind::invalid_project,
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
      throw CompilerError(CompilerErrorKind::invalid_project,
                          "invalid project configuration: " + detail);
    }
    try {
      domain::validate_project_paths(root, *parsed.value);
    } catch (const std::invalid_argument& error) {
      throw CompilerError(CompilerErrorKind::invalid_project, error.what());
    }
    return *parsed.value;
  } catch (const nlohmann::json::exception&) {
    throw CompilerError(CompilerErrorKind::invalid_project,
                        "project configuration is not valid JSON");
  }
}

domain::TextStatus parse_text_status(const std::string_view status) {
  if (status == "native") {
    return domain::TextStatus::native;
  }
  if (status == "ocr_unreviewed") {
    return domain::TextStatus::ocr_unreviewed;
  }
  if (status == "reviewed") {
    return domain::TextStatus::reviewed;
  }
  if (status == "failed") {
    return domain::TextStatus::failed;
  }
  if (status == "blank") {
    return domain::TextStatus::blank;
  }
  throw CompilerError(CompilerErrorKind::state_error,
                      "project database contains an unknown page text status");
}

/// Make title and phrase comparison stable across capitalization and common
/// punctuation without changing the original evidence text or byte offsets.
std::string normalize_match_text(const std::string_view text) {
  try {
    return domain::normalize_lexical_text(text);
  } catch (const std::invalid_argument&) {
    // Malformed text cannot establish lexical relevance. Explicit curation
    // remains separate from automatic matching and extraction validation.
    return {};
  }
}

bool contains_phrase(const std::string& normalized_text,
                     const std::string_view phrase) {
  if (phrase.empty() || normalized_text.empty()) {
    return false;
  }
  const auto padded_text = " " + normalized_text + " ";
  const auto padded_phrase = " " + std::string(phrase) + " ";
  return padded_text.find(padded_phrase) != std::string::npos;
}

std::vector<std::string> concept_terms(const std::string& normalized_title) {
  // Function words do not distinguish topics, but remain part of the higher
  // confidence full-title phrase match above this fallback.
  static const std::unordered_set<std::string> stop_words{
      "a", "an", "and", "as", "at", "by", "for", "from", "in",
      "into", "of", "on", "or", "the", "to", "with"};
  std::istringstream input(normalized_title);
  std::vector<std::string> all_terms;
  std::vector<std::string> meaningful_terms;
  for (std::string term; input >> term;) {
    all_terms.push_back(term);
    if (!stop_words.contains(term)) {
      meaningful_terms.push_back(std::move(term));
    }
  }
  return meaningful_terms.empty() ? all_terms : meaningful_terms;
}

bool contains_term_variant(const std::string& normalized_text,
                           const std::string& term) {
  if (contains_phrase(normalized_text, term)) {
    return true;
  }
  if (!std::ranges::all_of(term, [](const char character) {
        return character >= 'a' && character <= 'z';
      })) {
    return false;
  }
  // A small deterministic singular/plural fallback covers common concept
  // title differences without embedding domain-specific aliases.
  if (term.size() > 3U && term.ends_with('s')) {
    return contains_phrase(normalized_text,
                           std::string_view(term).substr(0, term.size() - 1U));
  }
  return contains_phrase(normalized_text, term + "s");
}

bool contains_all_terms(const std::string& normalized_text,
                        const std::vector<std::string>& terms) {
  return !terms.empty() &&
         std::ranges::all_of(terms, [&](const std::string& term) {
           return contains_term_variant(normalized_text, term);
         });
}

/// Full concept-title matches dominate all-term matches. The score is used
/// only for deterministic ordering; it contains no subject-specific keywords.
std::size_t relevance_score(const std::string& source_name,
                            const std::string& page_text,
                            const std::string& concept_title) {
  const auto normalized_name = normalize_match_text(source_name);
  const auto normalized_text = normalize_match_text(page_text);
  const auto normalized_title = normalize_match_text(concept_title);
  const auto terms = concept_terms(normalized_title);
  std::size_t score = 0;
  if (contains_phrase(normalized_name, normalized_title)) {
    score += 1'000;
  }
  if (contains_phrase(normalized_text, normalized_title)) {
    score += 800;
  }
  if (contains_all_terms(normalized_name, terms)) {
    score += 300;
  }
  if (contains_all_terms(normalized_text, terms)) {
    score += 200;
  }
  return score;
}

std::string first_issue(const std::vector<domain::ValidationIssue>& issues,
                        const std::string_view fallback) {
  if (issues.empty()) {
    return std::string(fallback);
  }
  return issues.front().path + ": " + issues.front().message;
}

CompilerErrorKind compiler_kind(const models::ModelErrorKind kind) {
  switch (kind) {
    case models::ModelErrorKind::invalid_project:
      return CompilerErrorKind::invalid_project;
    case models::ModelErrorKind::invalid_request:
      return CompilerErrorKind::validation_failed;
    case models::ModelErrorKind::state_error:
      return CompilerErrorKind::state_error;
  }
  return CompilerErrorKind::state_error;
}

std::unique_ptr<models::ModelRunner> make_model_runner(
    const std::filesystem::path& project_root) {
  try {
    return std::make_unique<models::ModelRunner>(project_root);
  } catch (const models::ModelError& error) {
    throw CompilerError(compiler_kind(error.kind()), error.what());
  }
}

std::unique_ptr<models::ModelRunner> make_model_runner(
    const std::filesystem::path& project_root,
    std::unique_ptr<models::LanguageModel> language_model) {
  try {
    return std::make_unique<models::ModelRunner>(
        project_root, std::move(language_model));
  } catch (const models::ModelError& error) {
    throw CompilerError(compiler_kind(error.kind()), error.what());
  }
}

/// Explain why compile found no evidence, and name the command that fixes it.
/// Pages waiting for review are the usual cause, and `--source` cannot help
/// with them, so say so instead of suggesting it.
std::string no_evidence_message(const CompileOptions& options,
                                const std::map<std::string, std::size_t>& waiting) {
  auto message = "no usable extracted pages matched concept '" + options.concept_title + "'";
  if (waiting.empty()) {
    if (!options.source_ids.empty()) {
      return message + "; the selected source(s) have no usable pages yet; run 'kc status' "
                       "to see what each one needs";
    }
    return message + "; pass --source to compile from explicitly curated sources";
  }
  std::size_t total = 0;
  for (const auto& [source_id, count] : waiting) total += count;
  message += "; " + std::to_string(total) + " matching page(s) are waiting for review";
  if (waiting.size() == 1U) {
    const auto& source_id = waiting.begin()->first;
    message += ". Review them with 'kc review extraction " + source_id +
               " --export-dir DIR', or submit a folder you already exported with --submit-dir";
  } else {
    message += " in sources";
    for (const auto& [source_id, count] : waiting) {
      message += " " + source_id + " (" + std::to_string(count) + ")";
    }
    message += ". Review each with 'kc review extraction SOURCE_ID --export-dir DIR'";
  }
  return message + ", then compile again";
}

}  // namespace

class Compiler::Impl {
 public:
  explicit Impl(std::filesystem::path project_root)
      : project_root_(std::filesystem::absolute(std::move(project_root))
                          .lexically_normal()),
        config_(read_config(project_root_)),
        model_runner_(make_model_runner(project_root_)) {
    verify_state_database();
  }

  Impl(std::filesystem::path project_root,
       std::unique_ptr<models::LanguageModel> language_model)
      : project_root_(std::filesystem::absolute(std::move(project_root))
                          .lexically_normal()),
        config_(read_config(project_root_)),
        model_runner_(make_model_runner(project_root_,
                                        std::move(language_model))) {
    verify_state_database();
  }

  /// `waiting`, when given, receives the number of pages per source that
  /// would have matched but are failed or still waiting for review.
  [[nodiscard]] std::vector<domain::ExtractedPage> select_evidence(
      const CompileOptions& options,
      std::unordered_map<std::string, nlohmann::json>* snapshots = nullptr,
      std::map<std::string, std::size_t>* waiting = nullptr) const {
    validate_options(options);
    return load_pages(options, snapshots, nullptr, false, waiting);
  }

  /// Load verified eligible pages. With `all_pages`, every eligible page of the
  /// filtered sources is returned in page order, without lexical ranking, and
  /// `pending_review` collects pages held for review (used by discovery).
  [[nodiscard]] std::vector<domain::ExtractedPage> load_pages(
      const CompileOptions& options,
      std::unordered_map<std::string, nlohmann::json>* snapshots,
      std::vector<std::uint32_t>* pending_review, const bool all_pages,
      std::map<std::string, std::size_t>* waiting = nullptr) const {
    static_cast<void>(read_config(project_root_));
    const std::unordered_set<std::uint32_t> page_filter(options.page_numbers.begin(),
                                                       options.page_numbers.end());

    try {
      storage::Database database(state_path());
      const auto requested_sources = validate_source_filters(
          database.native_handle(), options.source_ids);
      // Check the pin and select the pages in one read transaction, so they
      // cannot come from two different moments. validate_options guarantees
      // exactly one source when a version is pinned.
      ReadSnapshot snapshot(database);
      if (options.source_version_id) {
        require_version(database.native_handle(), options.source_ids.front(),
                        *options.source_version_id);
      }
      Statement statement(
          database.native_handle(),
          "SELECT p.page_id, p.source_version_id, p.page_number, "
          "p.image_path, p.text, p.text_status, s.source_id, s.display_name, "
          "p.evidence_revision, p.text_sha256, p.image_sha256, v.stored_path, v.sha256, "
          "p.extraction_method, p.require_review "
          "FROM source_pages p "
          "JOIN source_versions v "
          "ON v.source_version_id = p.source_version_id "
          "JOIN sources s ON s.source_id = v.source_id "
          "WHERE s.archived_at IS NULL AND p.is_current = 1 "
          "AND v.rowid = (SELECT MAX(v2.rowid) FROM source_versions v2 "
          "WHERE v2.source_id = s.source_id) "
          "ORDER BY lower(s.display_name), s.source_id, p.page_number, "
          "p.page_id");

      std::vector<CandidatePage> candidates;
      while (statement.step() == SQLITE_ROW) {
        const auto source_id = statement.text(6);
        if (!requested_sources.empty() &&
            !requested_sources.contains(source_id)) {
          continue;
        }
        const auto status = parse_text_status(statement.text(5));
        const auto text = statement.text(4);
        const auto require_review = statement.integer(14) != 0;
        const auto page_number = static_cast<std::uint32_t>(statement.integer(2));
        if (!page_filter.empty() && !page_filter.contains(page_number)) {
          continue;
        }
        if (options.source_version_id && statement.text(1) != options.source_version_id->value) {
          // Unreachable after require_version under one read; kept so a pinned
          // selection can never return another version's page.
          continue;
        }
        // A source filter narrows selection but does not grant review.
        const auto held_for_review = domain::needs_extraction_review(status, require_review);
        if (status == domain::TextStatus::failed || held_for_review) {
          if (pending_review && held_for_review) pending_review->push_back(page_number);
          // Count it only if it would have been selected once reviewed.
          if (waiting && (!requested_sources.empty() ||
                          relevance_score(statement.text(7), text, options.concept_title) != 0U)) {
            ++(*waiting)[source_id];
          }
          continue;
        }
        if (text.empty()) continue;

        CandidatePage candidate{
            .page = {.page_id = {statement.text(0)},
                     .source_version_id = {statement.text(1)},
                     .page_number =
                         static_cast<std::uint32_t>(statement.integer(2)),
                     .text = text,
                     .text_status = status,
                     .extraction_method = domain::parse_extraction_method(statement.text(13)),
                     .require_review = require_review},
            .source_id = source_id,
            .source_name = statement.text(7)};
        if (!statement.is_null(3)) {
          candidate.page.image_path = domain::path_from_utf8(statement.text(3));
        }
        candidate.evidence = evidence_snapshot(statement);
        candidate.normalized_source_name =
            normalize_match_text(candidate.source_name);
        candidate.relevance_score =
            all_pages ? 0U
                      : relevance_score(options.require_text_match ? "" : candidate.source_name, candidate.page.text,
                                        options.concept_title);
        if (candidate.relevance_score != 0U || !requested_sources.empty()) {
          candidates.push_back(std::move(candidate));
        }
      }

      // Explicit source filters are a human-curated escape hatch for topics
      // that are described implicitly, symbolically, or in another language.
      // If lexical matching found anything, keep its normal precision.
      const auto has_lexical_match =
          std::ranges::any_of(candidates, [](const CandidatePage& candidate) {
            return candidate.relevance_score != 0U;
          });
      // Pages chosen by concept discovery are all kept; ranking only orders them.
      if ((has_lexical_match || options.require_text_match) && page_filter.empty()) {
        std::erase_if(candidates, [](const CandidatePage& candidate) {
          return candidate.relevance_score == 0U;
        });
      }

      std::ranges::sort(candidates, [](const CandidatePage& left,
                                      const CandidatePage& right) {
        if (left.relevance_score != right.relevance_score) {
          return left.relevance_score > right.relevance_score;
        }
        if (left.normalized_source_name != right.normalized_source_name) {
          return left.normalized_source_name < right.normalized_source_name;
        }
        if (left.source_id != right.source_id) {
          return left.source_id < right.source_id;
        }
        if (left.page.page_number != right.page.page_number) {
          return left.page.page_number < right.page.page_number;
        }
        return left.page.page_id.value < right.page.page_id.value;
      });

      std::vector<domain::ExtractedPage> pages;
      pages.reserve(candidates.size());
      for (auto& candidate : candidates) {
        try {
          if (!domain::is_valid_source_text(candidate.page.text) ||
              source_import::sha256_text(candidate.page.text) !=
                  candidate.evidence["text_sha256"].get<std::string>()) {
            throw std::invalid_argument("selected page has invalid encoding or text SHA-256");
          }
          source_import::verify_retained_file(project_root_ / config_.paths.sources,
              project_root_ / domain::path_from_utf8(candidate.evidence["stored_path"].get<std::string>()),
              candidate.evidence["source_sha256"].get<std::string>());
          if (candidate.page.image_path) {
            source_import::verify_retained_file(project_root_ / config_.paths.cache,
                project_root_ / *candidate.page.image_path,
                candidate.evidence["image_sha256"].get<std::string>());
          }
        } catch (const std::exception& error) {
          throw CompilerError(CompilerErrorKind::validation_failed, error.what());
        }
        if (snapshots) {
          snapshots->emplace(candidate.page.page_id.value, candidate.evidence);
        }
        pages.push_back(std::move(candidate.page));
      }
      return pages;
    } catch (const storage::StorageError& error) {
      throw CompilerError(CompilerErrorKind::state_error,
                          "could not read compiler state: " +
                              std::string(error.what()));
    }
  }

  [[nodiscard]] CompileResult compile(const CompileOptions& options) {
    validate_options(options);
    const auto target = find_article_target(options.concept_title);
    std::optional<updates::ArticleBase> base;
    if (target.article_id) {
      try {
        storage::Database database(state_path());
        base = updates::load_base(database.native_handle(), project_root_, config_, *target.article_id);
      } catch (const std::invalid_argument& error) {
        throw CompilerError(CompilerErrorKind::validation_failed, error.what());
      }
    } else if (options.regenerate) {
      throw CompilerError(CompilerErrorKind::invalid_concept,
                          "--regenerate requires an existing applied article");
    }
    auto canonical_options = options;
    canonical_options.concept_title = target.title;
    std::unordered_map<std::string, nlohmann::json> snapshots;
    std::map<std::string, std::size_t> waiting;
    auto pages = select_evidence(canonical_options, &snapshots, &waiting);
    if (pages.empty()) {
      throw CompilerError(CompilerErrorKind::no_evidence,
                          no_evidence_message(options, waiting));
    }

    const auto operation = target.article_id
        ? domain::ProposalOperation::update_article
        : domain::ProposalOperation::create_article;
    models::ProposalGenerationRequest request{
        .concept_title = target.title,
        .operation = operation,
        .article_id = target.article_id,
        .concept_slug = target.slug,
        .pages = std::move(pages),
        .additive_update = base.has_value() && !options.regenerate,
        .known_concepts = {}};
    request.known_concepts = load_known_concepts(target.title, request.pages);
    models::ModelRunResult model_result;
    try {
      model_result = model_runner_->generate_concept(request);
    } catch (const models::ModelError& error) {
      throw CompilerError(compiler_kind(error.kind()), error.what());
    }
    if (model_result.status == domain::ModelRunStatus::failed) {
      throw CompilerError(
          CompilerErrorKind::model_failed,
          first_issue(model_result.issues, "local model request failed"));
    }
    if (model_result.status == domain::ModelRunStatus::invalid_response ||
        !model_result.proposal) {
      throw CompilerError(
          CompilerErrorKind::validation_failed,
          first_issue(model_result.issues,
                      "model response failed proposal validation"));
    }

    auto proposal = *model_result.proposal;
    const auto validation = validator_.validate_response(proposal, request);
    if (!validation) {
      mark_model_run_invalid(model_result.run_id, proposal,
                             validation.issues.size());
      throw CompilerError(
          CompilerErrorKind::validation_failed,
          first_issue(validation.issues,
                      "proposal failed compiler validation"));
    }

    // Link titles deterministically before reconciling: canonicalize known
    // titles, drop self-links, and add known articles named in cited quotes.
    models::link_known_concepts(
        proposal, request,
        base ? base->proposal.related_concepts : std::vector<domain::RelatedConcept>{});

    // Validate model additions against only newly selected evidence first.
    // Reconcile deterministically afterward: the model cannot remove old claims
    // or borrow a historical citation it was never shown.
    const auto selected_page_count = request.pages.size();
    std::unordered_set<std::string> latest_pages;
    for (const auto& page : request.pages) latest_pages.insert(page.page_id.value);
    if (base && !options.regenerate) {
      proposal = updates::accumulate(base->proposal, proposal);
      retain_evidence(*base, request.pages, snapshots);
      const auto accumulated = validator_.validate_response(proposal, request);
      if (!accumulated) {
        throw CompilerError(CompilerErrorKind::validation_failed,
                            first_issue(accumulated.issues, "retained evidence is invalid"));
      }
    }
    const auto proposal_id = domain::generate_proposal_id();
    persist_proposal(proposal_id, model_result.run_id, proposal,
                     target.article_id, snapshots, latest_pages, base, options.regenerate);
    return {
        .proposal_id = proposal_id,
        .model_run_id = model_result.run_id,
        .operation = operation,
        .article_id = target.article_id,
        .selected_page_count = selected_page_count};
  }

  [[nodiscard]] ConceptDiscoveryResult discover_concepts(
      const domain::SourceId& source_id,
      const std::function<void(const DiscoveryWindow&)>& on_window) const {
    validate_options({.concept_title = "discovery", .source_ids = {source_id}});
    ConceptDiscoveryResult result{.source_id = source_id,
                                  .source_version_id = latest_version(source_id),
                                  .model = std::string(model_runner_->model_name())};
    // Pinned: the pages read are those of the version the result names.
    const auto pages = load_pages(
        {.source_ids = {source_id}, .source_version_id = result.source_version_id}, nullptr,
        &result.pending_review_pages, true);
    result.eligible_page_count = pages.size();

    std::vector<models::DiscoveryPage> discovery_pages;
    discovery_pages.reserve(pages.size());
    for (const auto& page : pages) discovery_pages.push_back({page.page_number, page.text});
    const auto known_titles = open_and_applied_titles();

    std::vector<models::DiscoveredTitle> titles;
    for (auto& window : discovery_windows(std::move(discovery_pages))) {
      DiscoveryWindow report;
      for (const auto& page : window) report.pages.push_back(page.page_number);
      models::ConceptDiscoveryRunResult run;
      try {
        run = model_runner_->discover_concepts({.pages = std::move(window),
                                                .known_titles = known_titles});
      } catch (const models::ModelError& error) {
        throw CompilerError(compiler_kind(error.kind()), error.what());
      }
      report.run_id = run.run_id;
      report.status = run.status;
      if (!run.issues.empty()) report.error = run.issues.front().message;
      std::ranges::move(run.concepts, std::back_inserter(titles));
      if (on_window) on_window(report);
      result.windows.push_back(std::move(report));
    }

    // A revision imported while the model was reading would make these page
    // numbers describe a version the list no longer names.
    if (const auto latest = latest_version(source_id); latest != result.source_version_id) {
      throw CompilerError(CompilerErrorKind::invalid_state,
                          source_id.value + " got a new version (" + latest.value +
                              ") during discovery; run 'kc concepts " + source_id.value + "' again");
    }
    auto merged = merge_concept_candidates(titles);
    result.skipped = std::move(merged.skipped);
    resolve_discovered(merged.concepts, result);
    return result;
  }

  [[nodiscard]] std::vector<BulkCompileItem> compile_concepts(
      const domain::SourceId& source_id, const std::vector<ConceptCandidate>& concepts,
      const std::optional<domain::SourceVersionId>& expected_version,
      const std::function<void(const BulkCompileItem&)>& on_item) {
    validate_options({.concept_title = "bulk compile", .source_ids = {source_id}});
    const auto pinned = expected_version.value_or(latest_version(source_id));
    if (const auto latest = latest_version(source_id); latest != pinned) {
      throw CompilerError(CompilerErrorKind::invalid_state,
                          stale_list_message(source_id, pinned, latest));
    }
    bool stale = false;
    // Two model failures in a row usually mean the service is down; waiting
    // out a timeout for every remaining concept would only delay the report.
    constexpr int give_up_after_model_failures = 2;
    int consecutive_model_failures = 0;
    std::vector<BulkCompileItem> items;
    for (const auto& candidate : concepts) {
      BulkCompileItem item{.title = candidate.title};
      if (stale || consecutive_model_failures >= give_up_after_model_failures) {
        item.outcome = BulkCompileOutcome::not_attempted;
      } else if (auto open = open_proposal_for(candidate.title)) {
        item.outcome = BulkCompileOutcome::already_open;
        item.open_proposal_id = std::move(open);
      } else {
        try {
          item.result = compile({.concept_title = candidate.title,
                                 .source_ids = {source_id},
                                 .page_numbers = candidate.pages,
                                 .source_version_id = pinned,
                                 .require_text_match = candidate.require_text_match});
          item.outcome = BulkCompileOutcome::proposed;
          consecutive_model_failures = 0;
        } catch (const CompilerError& error) {
          item.outcome = BulkCompileOutcome::failed;
          item.error_kind = error.kind();
          item.error = error.what();
          consecutive_model_failures =
              error.kind() == CompilerErrorKind::model_failed ? consecutive_model_failures + 1 : 0;
          // The source moved on, either before selection (the pin refused it)
          // or during generation (publication refused the stale pages). The
          // rest of the list refers to the old version, so stop here.
          if (const auto latest = latest_version(source_id); latest != pinned) {
            stale = true;
            item.error_kind = CompilerErrorKind::invalid_state;
            item.error = stale_list_message(source_id, pinned, latest);
          }
        } catch (const storage::StorageError& error) {
          item.outcome = BulkCompileOutcome::failed;
          item.error_kind = CompilerErrorKind::state_error;
          item.error = error.what();
        }
      }
      if (on_item) on_item(item);
      items.push_back(std::move(item));
    }
    return items;
  }

 private:
  /// Fail with `invalid_state` unless `pinned` is still the source's latest
  /// version. Runs on the caller's connection and snapshot.
  static void require_version(sqlite3* connection, const domain::SourceId& source_id,
                              const domain::SourceVersionId& pinned) {
    Statement statement(connection,
                        "SELECT source_version_id FROM source_versions WHERE source_id = ? "
                        "ORDER BY rowid DESC LIMIT 1");
    statement.bind_text(1, source_id.value);
    if (statement.step() != SQLITE_ROW) {
      throw CompilerError(CompilerErrorKind::source_not_found,
                          "source has no imported version: " + source_id.value);
    }
    if (const domain::SourceVersionId latest{statement.text(0)}; latest != pinned) {
      throw CompilerError(CompilerErrorKind::invalid_state,
                          stale_list_message(source_id, pinned, latest));
    }
  }

  /// The newest version of an active source, which compile and discovery use.
  [[nodiscard]] domain::SourceVersionId latest_version(const domain::SourceId& source_id) const {
    try {
      storage::Database database(state_path());
      static_cast<void>(validate_source_filters(database.native_handle(), {source_id}));
      Statement statement(database.native_handle(),
                          "SELECT source_version_id FROM source_versions WHERE source_id = ? "
                          "ORDER BY rowid DESC LIMIT 1");
      statement.bind_text(1, source_id.value);
      if (statement.step() != SQLITE_ROW) {
        throw CompilerError(CompilerErrorKind::source_not_found,
                            "source has no imported version: " + source_id.value);
      }
      return {statement.text(0)};
    } catch (const storage::StorageError& error) {
      throw CompilerError(CompilerErrorKind::state_error,
                          "could not read compiler state: " + std::string(error.what()));
    }
  }

  /// Pending and approved proposals keyed by concept identity. Updates are
  /// included, unlike the create-only identity scan used for slugs.
  [[nodiscard]] std::unordered_map<std::string, domain::ProposalId> open_proposals() const {
    std::unordered_map<std::string, domain::ProposalId> open;
    storage::Database database(state_path());
    Statement statement(database.native_handle(),
                        "SELECT proposal_id, json_extract(payload_json, '$.article.title') "
                        "FROM proposals WHERE status IN ('pending', 'approved') "
                        "ORDER BY proposal_id");
    while (statement.step() == SQLITE_ROW) {
      const auto title = statement.text(1);
      if (title.empty()) continue;
      try {
        open.try_emplace(domain::concept_identity_key(title), domain::ProposalId{statement.text(0)});
      } catch (const std::invalid_argument&) {
        // Legacy payloads with unusable titles cannot match a new concept.
      }
    }
    return open;
  }

  [[nodiscard]] std::optional<domain::ProposalId> open_proposal_for(const std::string& title) const {
    std::string key;
    try {
      key = domain::concept_identity_key(title);
    } catch (const std::invalid_argument&) {
      return std::nullopt;  // compile reports the invalid title itself
    }
    auto open = open_proposals();
    const auto found = open.find(key);
    if (found == open.end()) return std::nullopt;
    return found->second;
  }

  /// Titles the discovery prompt asks the model to reuse.
  [[nodiscard]] std::vector<std::string> open_and_applied_titles() const {
    // Bound the prompt; a larger catalog would need retrieval, not a list.
    constexpr std::size_t max_known_titles = 200;
    std::vector<std::string> titles;
    storage::Database database(state_path());
    Statement statement(database.native_handle(),
                        "SELECT title FROM articles UNION "
                        "SELECT json_extract(payload_json, '$.article.title') FROM proposals "
                        "WHERE status IN ('pending', 'approved') ORDER BY 1 LIMIT ?");
    statement.bind_integer(1, static_cast<std::int64_t>(max_known_titles));
    while (statement.step() == SQLITE_ROW) {
      if (!statement.is_null(0)) titles.push_back(statement.text(0));
    }
    return titles;
  }

  /// Apply the same identity, slug, and destination checks compile uses, and
  /// decide each concept's action. Conflicts become skipped entries.
  void resolve_discovered(const std::vector<ConceptCandidate>& candidates,
                          ConceptDiscoveryResult& result) const {
    const auto open = open_proposals();
    std::unordered_set<std::string> seen;
    for (const auto& candidate : candidates) {
      storage::ConceptTarget target;
      try {
        target = find_article_target(candidate.title);
      } catch (const CompilerError& error) {
        if (error.kind() != CompilerErrorKind::invalid_concept) throw;
        result.skipped.push_back({candidate.title, error.what(), candidate.pages});
        continue;
      }
      const auto key = domain::concept_identity_key(target.title);
      // An applied article's stored spelling can fold two candidates together.
      if (!seen.insert(key).second) {
        result.skipped.push_back(
            {candidate.title, "same concept as '" + target.title + "' listed above", candidate.pages});
        continue;
      }
      DiscoveredConcept concept_entry{.title = target.title,
                                      .article_id = target.article_id,
                                      .pages = candidate.pages};
      if (const auto found = open.find(key); found != open.end()) {
        concept_entry.action = ConceptAction::already_open;
        concept_entry.open_proposal_id = found->second;
      } else {
        concept_entry.action =
            target.article_id ? ConceptAction::update : ConceptAction::create;
      }
      result.concepts.push_back(std::move(concept_entry));
    }
  }

  [[nodiscard]] std::filesystem::path state_path() const {
    try {
      domain::validate_project_paths(project_root_, config_);
    } catch (const std::invalid_argument& error) {
      throw CompilerError(CompilerErrorKind::invalid_project, error.what());
    }
    return project_root_ / config_.paths.state;
  }

  void verify_state_database() const {
    if (!std::filesystem::is_regular_file(state_path())) {
      throw CompilerError(
          CompilerErrorKind::invalid_project,
          "project state database does not exist; run 'kc init' first");
    }
  }

  static void validate_options(const CompileOptions& options) {
    try {
      static_cast<void>(domain::normalize_concept_title(options.concept_title));
    } catch (const std::invalid_argument& error) {
      throw CompilerError(CompilerErrorKind::invalid_concept, error.what());
    }
    for (const auto& source_id : options.source_ids) {
      if (source_id.value.empty()) {
        throw CompilerError(
            CompilerErrorKind::source_not_found,
            "source filters must not be empty");
      }
    }
    // Page numbers are per source, so a page filter needs exactly one.
    if ((!options.page_numbers.empty() || options.source_version_id) &&
        options.source_ids.size() != 1U) {
      throw CompilerError(CompilerErrorKind::validation_failed,
                          "a page or version restriction requires exactly one source");
    }
  }

  static std::unordered_set<std::string> validate_source_filters(
      sqlite3* connection,
      const std::vector<domain::SourceId>& source_ids) {
    if (source_ids.empty()) {
      return {};
    }

    std::unordered_set<std::string> requested;
    for (const auto& source_id : source_ids) {
      requested.insert(source_id.value);
    }
    Statement statement(
        connection,
        "SELECT source_id FROM sources WHERE archived_at IS NULL");
    while (statement.step() == SQLITE_ROW) {
      requested.erase(statement.text(0));
    }
    if (!requested.empty()) {
      throw CompilerError(
          CompilerErrorKind::source_not_found,
          "requested source does not exist or is archived: " +
              *std::ranges::min_element(requested));
    }

    std::unordered_set<std::string> result;
    for (const auto& source_id : source_ids) {
      result.insert(source_id.value);
    }
    return result;
  }

  /// Applied articles and concepts awaiting review that a new article may link
  /// to, excluding the target. Concepts named in the selected evidence come
  /// first, then the rest by title, up to max_known_concepts so a large vault
  /// cannot crowd the evidence out of the prompt.
  [[nodiscard]] std::vector<models::KnownConcept> load_known_concepts(
      const std::string& target_title,
      const std::vector<domain::ExtractedPage>& pages) const {
    constexpr std::size_t max_known_concepts = 200;
    std::vector<models::KnownConcept> known;
    std::unordered_set<std::string> seen{domain::concept_identity_key(target_title)};
    const auto add = [&](std::string title, std::vector<std::string> aliases) {
      try {
        if (seen.insert(domain::concept_identity_key(title)).second) {
          known.push_back({std::move(title), std::move(aliases)});
        }
      } catch (const std::invalid_argument&) {
        // A malformed legacy title cannot be linked; it is reported elsewhere.
      }
    };
    try {
      storage::Database database(state_path());
      // Aliases are indexed newline-separated from the article's frontmatter.
      Statement articles(database.native_handle(),
          "SELECT a.title, COALESCE(f.aliases, '') FROM articles a "
          "LEFT JOIN article_fts f ON f.article_id = a.article_id ORDER BY a.title");
      while (articles.step() == SQLITE_ROW) {
        std::vector<std::string> aliases;
        std::istringstream lines(articles.text(1));
        for (std::string alias; std::getline(lines, alias);) {
          if (!alias.empty()) aliases.push_back(std::move(alias));
        }
        add(articles.text(0), std::move(aliases));
      }
      // Pending and approved creates will become articles with these titles,
      // so compiling several new concepts links them to each other.
      Statement proposals(database.native_handle(),
          "SELECT payload_json FROM proposals WHERE operation = 'create_article' "
          "AND status IN ('pending', 'approved') ORDER BY created_at, proposal_id");
      while (proposals.step() == SQLITE_ROW) {
        const auto payload = nlohmann::json::parse(proposals.text(0), nullptr, false);
        if (!payload.is_object() || !payload.contains("article") ||
            !payload["article"].is_object() || !payload["article"].contains("title") ||
            !payload["article"]["title"].is_string()) {
          continue;  // Invalid stored proposals are rejected by review/apply.
        }
        std::vector<std::string> aliases;
        if (const auto& article = payload["article"];
            article.contains("aliases") && article["aliases"].is_array()) {
          for (const auto& alias : article["aliases"]) {
            if (alias.is_string()) aliases.push_back(alias.get<std::string>());
          }
        }
        add(payload["article"]["title"].get<std::string>(), std::move(aliases));
      }
    } catch (const storage::StorageError& error) {
      throw CompilerError(CompilerErrorKind::state_error,
                          "could not read known articles: " + std::string(error.what()));
    }

    std::string evidence;
    for (const auto& page : pages) evidence += normalize_match_text(page.text) + " ";
    const auto mentioned = [&](const models::KnownConcept& concept_entry) {
      const auto named = [&](const std::string& name) {
        const auto normalized = normalize_match_text(name);
        return !normalized.empty() && contains_phrase(evidence, normalized);
      };
      return named(concept_entry.title) || std::ranges::any_of(concept_entry.aliases, named);
    };
    std::ranges::stable_partition(known, mentioned);
    if (known.size() > max_known_concepts) known.resize(max_known_concepts);
    return known;
  }

  [[nodiscard]] storage::ConceptTarget find_article_target(
      const std::string_view concept_title) const {
    try {
      storage::Database database(state_path());
      auto target = storage::resolve_concept(database.native_handle(), concept_title);
      const auto path = target.vault_path.value_or(
          config_.paths.vault / domain::concept_filename(target.title));
      storage::validate_concept_destination(database.native_handle(), path, target.article_id);
      return target;
    } catch (const storage::ConceptIdentityError& error) {
      throw CompilerError(CompilerErrorKind::invalid_concept, error.what());
    } catch (const storage::StorageError& error) {
      throw CompilerError(CompilerErrorKind::state_error, error.what());
    }
  }

  void mark_model_run_invalid(const domain::RunId& run_id,
                              const domain::ArticleProposal& proposal,
                              const std::size_t issue_count) const {
    const auto serialized = nlohmann::json(proposal).dump();
    const auto diagnostic = nlohmann::json{
        {"redacted", true},
        {"response_sha256", source_import::sha256_text(serialized)},
        {"response_bytes", serialized.size()},
        {"validation_issue_count", issue_count}}
                                .dump();
    try {
      storage::Database database(state_path());
      Statement statement(
          database.native_handle(),
          "UPDATE model_runs SET status = 'invalid_response', "
          "response_json = ?, error_message = ? WHERE run_id = ?");
      statement.bind_text(1, diagnostic);
      statement.bind_text(2, "model response failed compiler validation");
      statement.bind_text(3, run_id.value);
      static_cast<void>(statement.step());
    } catch (const storage::StorageError& error) {
      throw CompilerError(CompilerErrorKind::state_error,
                          "could not update model-run validation state: " +
                              std::string(error.what()));
    }
  }

  static void insert_citation(sqlite3* connection,
                              const domain::ProposalId& proposal_id,
                              const std::string_view section_key,
                              const std::size_t block_index,
                              const domain::Citation& citation) {
    Statement statement(
        connection,
        "INSERT OR IGNORE INTO proposal_citations("
        "proposal_id, section_key, block_index, page_id, start_char, "
        "end_char, quote) VALUES (?, ?, ?, ?, ?, ?, ?)");
    statement.bind_text(1, proposal_id.value);
    statement.bind_text(2, section_key);
    statement.bind_integer(3, static_cast<std::int64_t>(block_index));
    statement.bind_text(4, citation.page_id.value);
    statement.bind_integer(5,
                           static_cast<std::int64_t>(citation.start_char));
    statement.bind_integer(6,
                           static_cast<std::int64_t>(citation.end_char));
    statement.bind_text(7, citation.quote);
    static_cast<void>(statement.step());
  }

  /// Reload retained historical pages from the applied proposal. Imported
  /// revisions/archiving affect new evidence selection, never existing claims.
  void retain_evidence(const updates::ArticleBase& base,
      std::vector<domain::ExtractedPage>& pages,
      std::unordered_map<std::string, nlohmann::json>& snapshots) const {
    storage::Database database(state_path());
    Statement row(database.native_handle(),
        "SELECT p.page_id, p.source_version_id, p.page_number, p.image_path, "
        "p.text, p.text_status, s.source_id, s.display_name, p.evidence_revision, "
        "p.text_sha256, p.image_sha256, v.stored_path, v.sha256, p.extraction_method, p.require_review "
        "FROM source_pages p JOIN source_versions v ON v.source_version_id = p.source_version_id "
        "JOIN sources s ON s.source_id = v.source_id WHERE p.page_id IN "
        "(SELECT pc.page_id FROM proposal_citations pc JOIN apply_runs r "
        "ON r.proposal_id = pc.proposal_id WHERE r.apply_run_id = ?)");
    row.bind_text(1, base.apply_run_id.value);
    while (row.step() == SQLITE_ROW) {
      auto snapshot = evidence_snapshot(row);
      if (snapshots.contains(row.text(0))) continue;
      try {
        if (!domain::is_valid_source_text(row.text(4)) ||
            source_import::sha256_text(row.text(4)) != row.text(9)) {
          throw std::invalid_argument("retained page text is corrupt");
        }
        source_import::verify_retained_file(project_root_ / config_.paths.sources,
            project_root_ / domain::path_from_utf8(row.text(11)), row.text(12));
        if (!row.is_null(3)) source_import::verify_retained_file(
            project_root_ / config_.paths.cache,
            project_root_ / domain::path_from_utf8(row.text(3)), row.text(10));
      } catch (const std::exception& error) {
        throw CompilerError(CompilerErrorKind::validation_failed, error.what());
      }
      domain::ExtractedPage page{.page_id = {row.text(0)},
          .source_version_id = {row.text(1)},
          .page_number = static_cast<std::uint32_t>(row.integer(2)),
          .text = row.text(4),
          .text_status = parse_text_status(row.text(5)),
          .extraction_method = domain::parse_extraction_method(row.text(13)),
          .require_review = row.integer(14) != 0};
      if (!row.is_null(3)) page.image_path = domain::path_from_utf8(row.text(3));
      snapshots.emplace(page.page_id.value, std::move(snapshot));
      pages.push_back(std::move(page));
    }
  }

  void persist_proposal(
      const domain::ProposalId& proposal_id,
      const domain::RunId& model_run_id,
      const domain::ArticleProposal& proposal,
      const std::optional<domain::ArticleId>& article_id,
      const std::unordered_map<std::string, nlohmann::json>& snapshots,
      const std::unordered_set<std::string>& latest_pages,
      const std::optional<updates::ArticleBase>& base,
      const bool regenerate) const {
    static_cast<void>(read_config(project_root_));
    try {
      storage::Database database(state_path());
      Transaction transaction(database);

      if (base) {
        try {
          const auto current_base = updates::load_base(database.native_handle(), project_root_, config_, *article_id);
          if (current_base.apply_run_id != base->apply_run_id ||
              current_base.managed_sha256 != base->managed_sha256) {
            throw std::invalid_argument("base article revision changed during generation; compile and review again");
          }
        } catch (const std::invalid_argument& error) {
          throw CompilerError(CompilerErrorKind::validation_failed, error.what());
        }
      }
      // Recheck every selected page under the publication write lock. A stale
      // generation cannot supersede prior proposals or publish citations.
      for (const auto& [page_id, expected] : snapshots) {
        const std::string freshness = latest_pages.contains(page_id)
            ? " AND p.is_current = 1 AND s.archived_at IS NULL AND v.rowid = (SELECT MAX(v2.rowid) FROM source_versions v2 WHERE v2.source_id = s.source_id)"
            : "";
        Statement page(database.native_handle(),
            "SELECT p.page_id, p.source_version_id, p.page_number, p.image_path, "
            "p.text, p.text_status, s.source_id, s.display_name, p.evidence_revision, "
            "p.text_sha256, p.image_sha256, v.stored_path, v.sha256, p.extraction_method, p.require_review "
            "FROM source_pages p JOIN source_versions v ON v.source_version_id = p.source_version_id "
            "JOIN sources s ON s.source_id = v.source_id WHERE p.page_id = ?" + freshness);
        page.bind_text(1, page_id);
        if (page.step() != SQLITE_ROW || evidence_snapshot(page) != expected) {
          throw CompilerError(CompilerErrorKind::validation_failed,
                              "selected evidence changed during generation; review and compile again");
        }
        try {
          source_import::verify_retained_file(project_root_ / config_.paths.sources,
              project_root_ / domain::path_from_utf8(page.text(11)), page.text(12));
          if (!page.is_null(3)) {
            source_import::verify_retained_file(project_root_ / config_.paths.cache,
                project_root_ / domain::path_from_utf8(page.text(3)), page.text(10));
          }
        } catch (const std::exception& error) {
          throw CompilerError(CompilerErrorKind::validation_failed, error.what());
        }
      }

      // Recheck after generation under the write lock: another compiler or
      // apply may have claimed the identity while the model was running.
      const auto current = storage::resolve_concept(
          database.native_handle(), proposal.article.title);
      storage::validate_concept_destination(database.native_handle(),
          current.vault_path.value_or(config_.paths.vault /
                                     domain::concept_filename(current.title)), article_id);
      if (current.article_id != article_id ||
          current.title != proposal.article.title ||
          current.slug != proposal.article.slug) {
        throw CompilerError(CompilerErrorKind::invalid_concept,
                            "concept identity changed during generation; compile again");
      }

      if (article_id) {
        Statement supersede(database.native_handle(),
            "UPDATE proposals SET status = 'superseded' WHERE article_id = ? "
            "AND status IN ('pending', 'approved')");
        supersede.bind_text(1, article_id->value);
        static_cast<void>(supersede.step());
      }
      // Use the same Unicode key for pending creates, including legacy
      // capitalization and whitespace variants; unrelated concepts survive.
      for (const auto& pending : current.pending_creates) {
        Statement supersede(database.native_handle(),
            "UPDATE proposals SET status = 'superseded' WHERE proposal_id = ? "
            "AND status IN ('pending', 'approved')");
        supersede.bind_text(1, pending.value);
        static_cast<void>(supersede.step());
      }

      const nlohmann::json payload = proposal;
      Statement insert(
          database.native_handle(),
          "INSERT INTO proposals(proposal_id, article_id, model_run_id, "
          "operation, payload_json, status, created_at) "
          "VALUES (?, ?, ?, ?, ?, 'pending', ?)");
      insert.bind_text(1, proposal_id.value);
      if (article_id) {
        insert.bind_text(2, article_id->value);
      } else {
        insert.bind_null(2);
      }
      insert.bind_text(3, model_run_id.value);
      insert.bind_text(4, domain::to_string(proposal.operation));
      insert.bind_text(5, payload.dump());
      insert.bind_text(6, utc_now());
      static_cast<void>(insert.step());

      if (base) {
        Statement update_base(database.native_handle(),
            "INSERT INTO proposal_update_bases(proposal_id, base_apply_run_id, managed_sha256, update_mode) VALUES (?, ?, ?, ?)");
        update_base.bind_text(1, proposal_id.value);
        update_base.bind_text(2, base->apply_run_id.value);
        update_base.bind_text(3, base->managed_sha256);
        update_base.bind_text(4, regenerate ? "regenerate" : "additive");
        static_cast<void>(update_base.step());
      }
      for (const auto& [page_id, evidence] : snapshots) {
        Statement insert_evidence(database.native_handle(),
            "INSERT INTO proposal_evidence(proposal_id, page_id, evidence_revision, "
            "text_sha256, image_sha256, source_sha256) VALUES (?, ?, ?, ?, ?, ?)");
        insert_evidence.bind_text(1, proposal_id.value);
        insert_evidence.bind_text(2, page_id);
        insert_evidence.bind_integer(3, evidence["revision"].get<std::int64_t>());
        insert_evidence.bind_text(4, evidence["text_sha256"].get<std::string>());
        if (evidence["image_sha256"].get<std::string>().empty()) {
          insert_evidence.bind_null(5);
        } else {
          insert_evidence.bind_text(5, evidence["image_sha256"].get<std::string>());
        }
        insert_evidence.bind_text(6, evidence["source_sha256"].get<std::string>());
        static_cast<void>(insert_evidence.step());
      }

      // Block indexes are contiguous per section key, even if a model emits
      // more than one section with the same key. Top-level related concepts
      // continue the related_concepts index so no normalized citation is lost
      // to the table's composite primary key.
      std::unordered_map<std::string, std::size_t> next_block_index;
      for (const auto& section : proposal.sections) {
        const auto section_key = std::string(domain::to_string(section.key));
        for (const auto& block : section.blocks) {
          const auto block_index = next_block_index[section_key]++;
          for (const auto& citation : block.citations) {
            insert_citation(database.native_handle(), proposal_id,
                            section_key, block_index, citation);
          }
        }
      }
      for (const auto& related : proposal.related_concepts) {
        const auto block_index = next_block_index["related_concepts"]++;
        for (const auto& citation : related.citations) {
          insert_citation(database.native_handle(), proposal_id,
                          "related_concepts", block_index, citation);
        }
      }
      transaction.commit();
    } catch (const storage::ConceptIdentityError& error) {
      throw CompilerError(CompilerErrorKind::invalid_concept, error.what());
    } catch (const storage::StorageError& error) {
      throw CompilerError(CompilerErrorKind::state_error,
                          "could not persist proposal: " +
                              std::string(error.what()));
    }
  }

  std::filesystem::path project_root_;
  domain::ProjectConfig config_;
  std::unique_ptr<models::ModelRunner> model_runner_;
  models::ProposalValidator validator_;
};

Compiler::Compiler(std::filesystem::path project_root)
    : impl_(std::make_unique<Impl>(std::move(project_root))) {}

Compiler::Compiler(std::filesystem::path project_root,
                   std::unique_ptr<models::LanguageModel> language_model)
    : impl_(std::make_unique<Impl>(std::move(project_root),
                                   std::move(language_model))) {}

Compiler::~Compiler() = default;
Compiler::Compiler(Compiler&&) noexcept = default;
Compiler& Compiler::operator=(Compiler&&) noexcept = default;

std::vector<domain::ExtractedPage> Compiler::select_evidence(
    const CompileOptions& options) const {
  return impl_->select_evidence(options);
}

CompileResult Compiler::compile(const CompileOptions& options) {
  try {
    return impl_->compile(options);
  } catch (const storage::StorageError& error) {
    throw CompilerError(CompilerErrorKind::state_error,
                        "could not read update history: " + std::string(error.what()));
  }
}

ConceptDiscoveryResult Compiler::discover_concepts(
    const domain::SourceId& source_id,
    const std::function<void(const DiscoveryWindow&)>& on_window) {
  try {
    return impl_->discover_concepts(source_id, on_window);
  } catch (const storage::StorageError& error) {
    throw CompilerError(CompilerErrorKind::state_error,
                        "could not read compiler state: " + std::string(error.what()));
  }
}

std::vector<BulkCompileItem> Compiler::compile_concepts(
    const domain::SourceId& source_id, const std::vector<ConceptCandidate>& concepts,
    const std::optional<domain::SourceVersionId>& expected_version,
    const std::function<void(const BulkCompileItem&)>& on_item) {
  try {
    return impl_->compile_concepts(source_id, concepts, expected_version, on_item);
  } catch (const storage::StorageError& error) {
    throw CompilerError(CompilerErrorKind::state_error,
                        "could not read compiler state: " + std::string(error.what()));
  }
}

}  // namespace kc::compiler
