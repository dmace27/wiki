#pragma once

#include "kc/domain/types.hpp"
#include <nlohmann/json.hpp>
#include "kc/vault/preview.hpp"
#include "kc/extraction/adapters.hpp"
#include "kc/models/language_model.hpp"
#include "kc/review/suggestion_check.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace kc::source_import { class RetainedFiles; }

namespace kc::review {

/// Stable failure categories used by the CLI's documented exit-code mapping.
enum class ReviewErrorKind {
  invalid_project,
  source_not_found,
  page_not_found,
  proposal_not_found,
  invalid_state,
  invalid_input,
  state_error,
};

/// A classified failure while reading or changing review state.
class ReviewError : public std::runtime_error {
 public:
  ReviewError(ReviewErrorKind kind, const std::string& message)
      : std::runtime_error(message), kind_(kind) {}

  [[nodiscard]] ReviewErrorKind kind() const noexcept { return kind_; }

 private:
  ReviewErrorKind kind_;
};

/// One extraction page with the three values a reviewer must inspect together.
struct ExtractionReviewPage {
  domain::PageId page_id;
  std::uint32_t page_number{1};
  std::optional<std::filesystem::path> image_path;
  std::optional<domain::Sha256> image_sha256;
  std::string text;
  domain::TextStatus text_status{domain::TextStatus::failed};
  domain::ExtractionMethod extraction_method{domain::ExtractionMethod::unknown};
  bool require_review{false};
};

/// Reviewable extraction state for the latest immutable source version.
struct ExtractionReview {
  domain::SourceId source_id;
  domain::SourceVersionId source_version_id;
  std::string display_name;
  domain::SourceKind source_kind{domain::SourceKind::text};
  std::vector<ExtractionReviewPage> pages;
};

/// The durable result of one reviewer-authored text correction.
struct PageCorrectionResult {
  domain::SourceId source_id;
  domain::SourceVersionId source_version_id;
  domain::PageId page_id;
  std::optional<domain::PageId> previous_page_id;
  std::uint32_t page_number{1};
  domain::Sha256 text_sha256;
};

/// Read-only comparison of reviewer text against a page's current draft.
///
/// It lets a reviewer check the exact change, beside the same verified image,
/// before submitting. Building it records no review state. Submitting the text
/// later with `draft_text_sha256` as the expected hash binds the correction to
/// this draft, so a re-extraction or competing correction is not overwritten.
struct PageCorrectionPreview {
  /// The inspected draft: page identity, image, text, status, and method.
  ExtractionReviewPage page;
  domain::Sha256 draft_text_sha256;
  domain::Sha256 corrected_text_sha256;
  /// Line-oriented unified diff from draft to correction; empty if unchanged.
  std::string diff;
  /// True when the correction is byte-identical to the draft. Submitting it
  /// then records the draft as reviewed unchanged, like acceptance.
  bool unchanged{false};
  /// True when proposal citations or captured context reference the draft.
  /// Submission then creates a new current page and retains the draft row.
  bool creates_new_page_identity{false};
  /// Whether compilation can use the page before submission. After a
  /// submission the page is `reviewed` and eligible.
  bool compile_eligible_now{false};
};

/// One draft written by a batch export.
struct ExportedPage {
  std::uint32_t page_number{1};
  std::filesystem::path text_path;
  std::optional<std::filesystem::path> image_path;
};

/// Result of exporting every page that still needs a reviewer.
struct BatchExportResult {
  domain::SourceId source_id;
  domain::SourceVersionId source_version_id;
  std::filesystem::path directory;
  /// Empty when nothing needs review; no directory is created then.
  std::vector<ExportedPage> pages;
};

/// One page of a batch export folder, as its manifest describes it.
struct ExportFolderPage {
  std::uint32_t page_number{1};
  /// The page identity that was exported; a newer extraction replaces it.
  domain::PageId page_id;
  /// True when a suggestion was generated and its file is still there.
  bool has_suggestion{false};
  /// Hash of the text that was exported; a page read again has another one.
  std::string draft_text_sha256{};
  /// The draft file a reviewer may edit, and the suggestion beside it.
  std::filesystem::path text_path{};
  std::filesystem::path suggestion_path{};
};

/// The folder the latest batch export of a source went to.
struct ExportFolder {
  std::filesystem::path directory;
  domain::SourceId source_id;
  domain::SourceVersionId source_version_id;
  std::vector<ExportFolderPage> pages;
};

/// Read one export folder without changing it. Returns nothing when its
/// manifest is missing or unreadable, as after an interrupted export.
[[nodiscard]] std::optional<ExportFolder> read_export_folder(
    const std::filesystem::path& directory);

/// Copy suggestions into `to` from another export folder, for pages whose
/// identity and exported text are the same in both. Suggestions already in
/// `to`, and files edited since they were generated, are left alone. Returns
/// how many were copied.
std::size_t copy_matching_suggestions(const std::filesystem::path& from,
                                      const std::filesystem::path& to);

/// Find the folder recorded by the latest `export_pending_pages` call for a
/// source, without changing anything. Returns nothing when no export was
/// recorded, or when the folder or its manifest is gone or unreadable.
[[nodiscard]] std::optional<ExportFolder> find_export_folder(
    const std::filesystem::path& project_root, const domain::ProjectConfig& config,
    const domain::SourceId& source_id);

/// What a batch submission did with one exported page.
enum class BatchPageOutcome {
  corrected,         ///< The edited text was recorded as reviewed.
  accepted,          ///< The unedited draft was accepted on request.
  suggestion_accepted,  ///< The model's suggestion was accepted on request.
  already_reviewed,  ///< An earlier submission already recorded this text.
  unedited,          ///< The draft was not edited, so the page is still pending.
  failed,            ///< The page was refused; its review state is unchanged.
};

/// Convert an outcome to its stable snake_case JSON value.
[[nodiscard]] std::string_view to_string(BatchPageOutcome value);

struct BatchPageFailure {
  ReviewErrorKind kind{ReviewErrorKind::state_error};
  std::string message;
};

/// `correction` is set for newly submitted pages, `failure` for failed ones.
struct BatchPageResult {
  std::uint32_t page_number{1};
  BatchPageOutcome outcome{BatchPageOutcome::unedited};
  std::optional<PageCorrectionResult> correction;
  std::optional<BatchPageFailure> failure;
};

/// What a suggestion run did with one exported page.
enum class SuggestionOutcome {
  suggested,          ///< A new suggestion was saved.
  already_suggested,  ///< An earlier run saved one; it was kept.
  not_needed,         ///< The page is already reviewed or its draft was edited.
  blank,              ///< The page has nothing on it, so the model was not asked.
  not_attempted,      ///< Skipped because the model kept failing.
  failed,             ///< No suggestion was saved; see `error`.
};

/// Convert an outcome to its stable snake_case JSON value.
[[nodiscard]] std::string_view to_string(SuggestionOutcome value);

/// Side-by-side document `suggest_exported_pages` writes into the folder.
inline constexpr std::string_view suggestion_review_name = "review.html";

/// `text_path` is set when a suggestion exists, `error` when the page failed.
struct PageSuggestionResult {
  std::uint32_t page_number{1};
  SuggestionOutcome outcome{SuggestionOutcome::failed};
  std::optional<std::filesystem::path> text_path;
  /// Lines to check first. No flags does not mean the suggestion is correct.
  std::vector<SuggestionFlag> flags;
  /// What was too long to compare, where missing flags mean nothing.
  UncheckedParts unchecked;
  std::optional<std::string> error;
};

/// Compact proposal metadata used by `kc proposal list`.
struct ProposalSummary {
  domain::ProposalId proposal_id;
  std::optional<domain::ArticleId> article_id;
  domain::ProposalOperation operation{
      domain::ProposalOperation::create_article};
  domain::ProposalStatus status{domain::ProposalStatus::pending};
  std::string title;
  domain::Timestamp created_at;
  std::optional<domain::Timestamp> reviewed_at;
  std::optional<std::string> review_reason;
};

/// A normalized citation joined to the source evidence needed to assess it.
struct CitationEvidence {
  std::string section_key;
  std::size_t block_index{0};
  domain::Citation citation;
  domain::SourceId source_id;
  std::string source_name;
  domain::SourceKind source_kind{domain::SourceKind::text};
  domain::SourceVersionId source_version_id;
  std::uint32_t page_number{1};
  std::optional<std::filesystem::path> image_path;
  std::string extracted_text;
  domain::TextStatus text_status{domain::TextStatus::failed};
};

/// Complete, read-only proposal inspection data.
struct ProposalReview {
  ProposalSummary summary;
  domain::ArticleProposal proposal;
  std::vector<CitationEvidence> citation_evidence;
  /// Immutable before/after claims, explicit removal list, mode, and base.
  std::optional<nlohmann::json> update_changes;
  vault::ArticlePreview preview;
};

/// Implements the minimal extraction and proposal review surface.
///
/// This service uses only the read-only preview capability of the vault layer.
/// It never mutates articles. Review actions record extraction acceptance or
/// correction revisions, rejection decisions, and unused approval revocation.
class ReviewService {
 public:
  explicit ReviewService(std::filesystem::path project_root);

  /// Load the latest extracted version and return image, text, and status for
  /// every page in page-number order.
  [[nodiscard]] ExtractionReview review_extraction(
      const domain::SourceId& source_id) const;

  /// Correct a current page and mark it reviewed. Referenced evidence receives
  /// a new page identity linked to the immutable predecessor; uncited evidence
  /// updates in place with a monotonic revision. Optional expectations bind
  /// acceptance to the exact text/page inspected by the caller.
  [[nodiscard]] PageCorrectionResult correct_page_text(
      const domain::SourceId& source_id, std::uint32_t page_number,
      std::string corrected_text,
      const std::optional<domain::PageId>& expected_page_id = std::nullopt,
      const std::optional<std::string>& expected_text_sha256 = std::nullopt) const;

  /// Record a person's judgement that a page has nothing on it, for pages
  /// extraction couldn't read or misread. It then counts as `blank`: it needs
  /// no review and is never sent to a model. A later correction undoes it.
  [[nodiscard]] PageCorrectionResult mark_page_blank(
      const domain::SourceId& source_id, std::uint32_t page_number,
      const domain::PageId& expected_page_id, const std::string& expected_text_sha256) const;

  /// Compare reviewer text with the current draft without changing state.
  /// Applies the same text validation as `correct_page_text`. When
  /// `expected_text_sha256` is given, a draft that has since changed fails
  /// with `invalid_state`, as the matching submission would.
  [[nodiscard]] PageCorrectionPreview preview_page_correction(
      const domain::SourceId& source_id, std::uint32_t page_number,
      const std::string& corrected_text,
      const std::optional<std::string>& expected_text_sha256 = std::nullopt) const;

  /// Record human acceptance of the inspected text without requiring a copy.
  /// `expected_text_sha256` binds acceptance to a draft inspected earlier,
  /// such as one exported for side-by-side comparison with the page image.
  [[nodiscard]] PageCorrectionResult accept_page_text(
      const domain::SourceId& source_id, std::uint32_t page_number,
      const std::optional<std::string>& expected_text_sha256 = std::nullopt) const;
  /// Write each pending or failed page's text and image, plus a manifest of
  /// draft hashes, into a new or empty directory. Changes no review state, but
  /// records the folder so `find_export_folder` (and `kc status`) can find it.
  [[nodiscard]] BatchExportResult export_pending_pages(
      const domain::SourceId& source_id, const std::filesystem::path& directory) const;
  /// Submit the edited files of an exported directory, each page on its own, so
  /// one refused page never blocks others. Rerunning is safe. Unedited drafts
  /// stay pending unless `accept_unchanged` is set. `accept_suggestions` lists
  /// pages whose model suggestion the reviewer checked; it is submitted instead
  /// of the draft, and refused if the file changed since it was generated or
  /// holds nothing but `[illegible]`.
  [[nodiscard]] std::vector<BatchPageResult> submit_exported_pages(
      const domain::SourceId& source_id, const std::filesystem::path& directory,
      bool accept_unchanged = false,
      const std::vector<std::uint32_t>& accept_suggestions = {}) const;
  /// Save a model's transcription beside each exported draft that still needs
  /// one. Changes no review state: a suggestion counts only once accepted.
  /// Progress is saved per page, so an interrupted run can be repeated.
  /// Flags doubtful lines, including in earlier suggestions, and finishes by
  /// rewriting `suggestion_review_name` for every page that has a suggestion.
  /// `on_page` reports each result as soon as it is known.
  [[nodiscard]] std::vector<PageSuggestionResult> suggest_exported_pages(
      const domain::SourceId& source_id, const std::filesystem::path& directory,
      models::LanguageModel& model,
      const std::function<void(const PageSuggestionResult&)>& on_page = {}) const;
  /// Return the project's Ollama connection settings, for callers that build
  /// the model passed to `suggest_exported_pages`.
  [[nodiscard]] const domain::OllamaConfig& ollama_config() const noexcept;
  /// Return an absolute, containment/hash-verified image for a selected page.
  [[nodiscard]] std::filesystem::path page_image(const domain::SourceId& source_id,
                                               std::uint32_t page_number) const;
  /// Launch the verified image through a direct argv call, with no shell.
  /// An injected runner keeps terminal opening verifiable without starting GUI apps.
  [[nodiscard]] std::filesystem::path open_page_image(const domain::SourceId& source_id,
      std::uint32_t page_number, extraction::CommandRunner& runner) const;
  /// Open the exact image from an inspected snapshot, pairing it with the same
  /// text even if a later extraction changes the current pointer.
  [[nodiscard]] std::filesystem::path open_page_image(const ExtractionReviewPage& snapshot,
      extraction::CommandRunner& runner) const;
  /// Move an unused approval back to pending; never writes the vault.
  void revoke_approval(const domain::ProposalId& proposal_id) const;

  /// List proposals, optionally restricted to one exact persisted status.
  [[nodiscard]] std::vector<ProposalSummary> list_proposals(
      std::optional<domain::ProposalStatus> status = std::nullopt) const;

  /// Load immutable proposal sections and every normalized citation joined to
  /// its page image, extracted text, and extraction status.
  [[nodiscard]] ProposalReview review_proposal(
      const domain::ProposalId& proposal_id,
      const vault::ApplyOptions& options = {}) const;
  /// Reuse verification only within the enclosing read operation.
  [[nodiscard]] ProposalReview review_proposal(
      const domain::ProposalId& proposal_id, const vault::ApplyOptions& options,
      source_import::RetainedFiles& files) const;

  /// Reject pending or unused approved work without changing a vault file.
  void reject_proposal(const domain::ProposalId& proposal_id,
                       std::optional<std::string> reason = std::nullopt) const;

 private:
  [[nodiscard]] ExtractionReview review_extraction(
      const domain::SourceId& source_id, source_import::RetainedFiles& files) const;

  [[nodiscard]] bool still_pending(const domain::SourceId& source_id, const ExtractionReviewPage& page) const;

  /// Shared by corrections and blank marks: keep referenced evidence, check
  /// the caller's expectations, and store the page under a new revision.
  [[nodiscard]] PageCorrectionResult store_page_text(
      const domain::SourceId& source_id, std::uint32_t page_number, const std::string& text,
      domain::TextStatus status, const std::optional<domain::PageId>& expected_page_id,
      const std::optional<std::string>& expected_text_sha256, source_import::RetainedFiles& files,
      bool pending_only = false) const;

  std::filesystem::path project_root_;
  domain::ProjectConfig config_;
};

}  // namespace kc::review
