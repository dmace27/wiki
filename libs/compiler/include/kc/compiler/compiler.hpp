#pragma once

#include "kc/domain/types.hpp"
#include "kc/models/concept_discovery.hpp"
#include "kc/models/language_model.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace kc::compiler {

/// The user-controlled inputs to one proposal compilation.
struct CompileOptions {
  std::string concept_title;
  std::vector<domain::SourceId> source_ids;
  /// Explicitly propose replacement; review lists every removed approved claim.
  bool regenerate{false};
  /// Restrict evidence to these physical pages of the one source in
  /// `source_ids`. Every eligible listed page is sent, even without a lexical
  /// match, because concept discovery found the concept there. Bulk compile
  /// uses this so a concept never receives the whole notebook.
  std::vector<std::uint32_t> page_numbers;
  /// Require the one source in `source_ids` to still be at this version when
  /// evidence is selected, or fail with `invalid_state`. Bulk compile pins the
  /// version its concept list was made from, so page numbers found in one
  /// version are never applied to another.
  std::optional<domain::SourceVersionId> source_version_id;
  /// A note selected by the app is not an explicit CLI evidence override.
  bool require_text_match{false};
};

/// Durable identifiers returned after a pending proposal is committed.
struct CompileResult {
  domain::ProposalId proposal_id;
  domain::RunId model_run_id;
  domain::ProposalOperation operation{
      domain::ProposalOperation::create_article};
  std::optional<domain::ArticleId> article_id;
  std::size_t selected_page_count{0};
};

enum class CompilerErrorKind {
  invalid_project,
  invalid_concept,
  source_not_found,
  no_evidence,
  model_failed,
  validation_failed,
  /// The request no longer matches project state, such as a concept list made
  /// from an older source version.
  invalid_state,
  state_error
};

/// A classified compiler failure suitable for mapping to the CLI exit contract.
class CompilerError : public std::runtime_error {
 public:
  CompilerError(CompilerErrorKind kind, const std::string& message)
      : std::runtime_error(message), kind_(kind) {}

  [[nodiscard]] CompilerErrorKind kind() const noexcept { return kind_; }

 private:
  CompilerErrorKind kind_;
};

/// What bulk compile will do with a discovered concept.
enum class ConceptAction {
  create,        ///< No article yet; compile proposes a new one.
  update,        ///< An applied article has this identity; compile adds to it.
  already_open,  ///< A pending or approved proposal exists; it is left alone.
};
[[nodiscard]] std::string_view to_string(ConceptAction value);

/// A concept title and the source pages it was found on.
struct ConceptCandidate {
  std::string title;
  std::vector<std::uint32_t> pages;
  /// For manually entered titles without discovery page references.
  bool require_text_match{false};
};

/// A title that discovery could not turn into a compilable concept.
struct SkippedConcept {
  std::string title;
  std::string reason;
  std::vector<std::uint32_t> pages;
};

/// Result of merging untrusted model titles by concept identity alone.
struct MergedConcepts {
  /// One entry per identity key, in order of first appearance. The title is
  /// the first normalized spelling; pages are the sorted union.
  std::vector<ConceptCandidate> concepts;
  /// Nonportable titles and distinct titles whose slugs collide.
  std::vector<SkippedConcept> skipped;
};

/// Merge model output using the concept identity rules (NFC, whitespace, full
/// case folding). There is no semantic merge: "Bayes' Law" and "Bayes'
/// Theorem" stay distinct. Pure and deterministic.
[[nodiscard]] MergedConcepts merge_concept_candidates(
    const std::vector<models::DiscoveredTitle>& titles);

/// Character budget for the page text of one discovery request. It keeps the
/// prompt, schema, and reply inside a small local model's default context.
inline constexpr std::size_t discovery_window_chars = 6000;

/// Pack consecutive pages into windows whose text fits `budget`. A page longer
/// than the budget gets a window of its own and is never split.
[[nodiscard]] std::vector<std::vector<models::DiscoveryPage>> discovery_windows(
    std::vector<models::DiscoveryPage> pages, std::size_t budget = discovery_window_chars);

/// A concept ready for bulk compile, resolved against current project state.
struct DiscoveredConcept {
  /// Canonical display title: an applied article keeps its stored spelling.
  std::string title;
  ConceptAction action{ConceptAction::create};
  std::optional<domain::ArticleId> article_id;
  std::optional<domain::ProposalId> open_proposal_id;
  std::vector<std::uint32_t> pages;
};

/// One discovery request over a window of pages.
struct DiscoveryWindow {
  std::vector<std::uint32_t> pages;
  domain::RunId run_id;
  domain::ModelRunStatus status{domain::ModelRunStatus::failed};
  /// First issue for a failed or invalid reply.
  std::optional<std::string> error;
};

/// Everything `kc concepts` reports. Also the format of a concept list file.
struct ConceptDiscoveryResult {
  domain::SourceId source_id;
  domain::SourceVersionId source_version_id;
  std::string model;
  std::size_t eligible_page_count{0};
  /// Pages compile cannot use yet because they still need review.
  std::vector<std::uint32_t> pending_review_pages;
  std::vector<DiscoveryWindow> windows;
  std::vector<DiscoveredConcept> concepts;
  std::vector<SkippedConcept> skipped;

  /// True when every window produced a validated reply.
  [[nodiscard]] bool complete() const;
};

/// The editable JSON concept list written by `kc concepts --out`.
[[nodiscard]] nlohmann::json concept_list_json(const ConceptDiscoveryResult& result);

/// The parts of a concept list that bulk compile uses.
struct ConceptList {
  domain::SourceId source_id;
  domain::SourceVersionId source_version_id;
  std::vector<ConceptCandidate> concepts;
};

/// Parse a concept list. Only `title` and `pages` of each concept are used;
/// actions are recomputed when compiling. Throws CompilerError
/// (`validation_failed`) for a malformed list.
[[nodiscard]] ConceptList parse_concept_list(const nlohmann::json& document);

enum class BulkCompileOutcome {
  proposed,       ///< A new pending proposal was created.
  already_open,   ///< A pending or approved proposal exists, so it was skipped.
  failed,         ///< This concept failed; see `error_kind` and `error`.
  not_attempted,  ///< Skipped because the model kept failing.
};
[[nodiscard]] std::string_view to_string(BulkCompileOutcome value);

/// What bulk compile did with one concept.
struct BulkCompileItem {
  std::string title;
  BulkCompileOutcome outcome{BulkCompileOutcome::failed};
  std::optional<CompileResult> result;
  std::optional<domain::ProposalId> open_proposal_id;
  std::optional<CompilerErrorKind> error_kind;
  std::string error;
};

/// Select source evidence, generate a validated proposal, and persist it.
///
/// This service never writes to the vault. The production constructor uses the
/// model configured in `kc.json`; the injectable constructor keeps integration
/// tests local and deterministic without weakening the model validation path.
class Compiler {
 public:
  explicit Compiler(std::filesystem::path project_root);
  Compiler(std::filesystem::path project_root,
           std::unique_ptr<models::LanguageModel> language_model);
  ~Compiler();

  Compiler(const Compiler&) = delete;
  Compiler& operator=(const Compiler&) = delete;
  Compiler(Compiler&&) noexcept;
  Compiler& operator=(Compiler&&) noexcept;

  /// Return relevant evidence in the exact deterministic order sent to the
  /// model. Only active sources and their latest immutable versions are used.
  [[nodiscard]] std::vector<domain::ExtractedPage> select_evidence(
      const CompileOptions& options) const;

  /// Create one immutable pending proposal and its normalized citation rows.
  [[nodiscard]] CompileResult compile(const CompileOptions& options);

  /// Ask the model which concepts the source's eligible pages cover, one
  /// window at a time, then merge them by identity and resolve each against
  /// existing articles and open proposals. Writes only model-run audit rows.
  /// The pages and the reported `source_version_id` come from one read; if the
  /// source gets a new version before discovery finishes, this throws
  /// `invalid_state` instead of reporting a mixed result.
  /// A failed window is reported and does not stop later windows.
  [[nodiscard]] ConceptDiscoveryResult discover_concepts(
      const domain::SourceId& source_id,
      const std::function<void(const DiscoveryWindow&)>& on_window = {});

  /// Compile each concept on its own from its pages of `source_id`, creating
  /// one pending proposal per concept. Concepts with an open proposal are
  /// skipped, so an interrupted run can be repeated. One failure never stops
  /// the others, except a source change: every compile is pinned to
  /// `expected_version` (default: the latest version when the batch starts).
  /// If it is not the latest before the first concept, this throws
  /// `invalid_state` before any model call. If the source changes during the
  /// batch, the affected concept fails with `invalid_state`, no proposal is
  /// created from the new version, and later concepts are `not_attempted`.
  [[nodiscard]] std::vector<BulkCompileItem> compile_concepts(
      const domain::SourceId& source_id, const std::vector<ConceptCandidate>& concepts,
      const std::optional<domain::SourceVersionId>& expected_version = std::nullopt,
      const std::function<void(const BulkCompileItem&)>& on_item = {});

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace kc::compiler
