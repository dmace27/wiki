#pragma once

#include "kc/domain/types.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace kc::status {

/// Separates a missing or invalid project (exit 2) from unreadable state (exit 6).
enum class StatusErrorKind { invalid_project, state_error };

/// Failure to read a project's configuration or state database.
class StatusError : public std::runtime_error {
 public:
  StatusError(StatusErrorKind kind, const std::string& message)
      : std::runtime_error(message), kind_(kind) {}

  /// Return the classification used for the CLI error code and exit status.
  [[nodiscard]] StatusErrorKind kind() const noexcept { return kind_; }

 private:
  StatusErrorKind kind_;
};

/// The batch review folder last exported for a source, when it still holds
/// pages that need review.
struct ReviewFolder {
  std::filesystem::path directory;
  /// Exported pages that are still the current, unreviewed (or failed) page.
  std::size_t pending_pages{0};
  /// Of those, the pages that have no model suggestion yet.
  std::size_t pages_without_suggestion{0};
};

/// One active source and the page state of its latest version only. Earlier
/// versions and superseded page identities are history, not pending work.
struct SourceSummary {
  domain::SourceId source_id;
  std::string display_name;
  domain::SourceKind source_kind{domain::SourceKind::text};
  bool handwritten{false};
  domain::SourceVersionId latest_version_id;
  std::string original_filename;
  std::size_t version_count{0};
  /// Status of the latest extraction run of the latest version, if any.
  std::optional<std::string> extraction_status;
  std::size_t page_count{0};
  /// Pages compile may use: not failed, blank, or waiting for review.
  std::size_t ready_pages{0};
  std::size_t pending_review_pages{0};
  std::size_t failed_pages{0};
  std::size_t blank_pages{0};
  /// Set when an exported folder still holds pages to submit, so the next
  /// step is to suggest or submit there rather than to export again.
  std::optional<ReviewFolder> review_folder;
};

/// A proposal that still needs a decision (pending) or an apply (approved).
struct OpenProposal {
  domain::ProposalId proposal_id;
  domain::ProposalStatus status{domain::ProposalStatus::pending};
  domain::ProposalOperation operation{domain::ProposalOperation::create_article};
  std::string title;
  domain::Timestamp created_at;
};

struct ProposalCounts {
  std::size_t pending{0};
  std::size_t approved{0};
  std::size_t rejected{0};
  std::size_t applied{0};
  std::size_t superseded{0};
};

struct ArticleSummary {
  domain::ArticleId article_id;
  std::string title;
  std::filesystem::path vault_path;
  domain::Timestamp updated_at;
};

/// Interrupted work that the next state-changing command, or `kc recover`,
/// will reconcile.
struct RecoveryWork {
  /// Apply/restore journals left by an interrupted vault write.
  std::size_t interrupted_operations{0};
  /// Extraction runs still marked running: active now, or interrupted.
  std::size_t running_extractions{0};

  /// Report whether any recovery work exists.
  [[nodiscard]] bool any() const noexcept {
    return interrupted_operations != 0U || running_extractions != 0U;
  }
};

struct ProjectStatus {
  std::filesystem::path project_root;
  std::filesystem::path vault_path;
  std::vector<SourceSummary> sources;
  ProposalCounts proposals;
  std::vector<OpenProposal> open_proposals;
  std::vector<ArticleSummary> articles;
  RecoveryWork recovery;
};

/// Suggest the one `kc` command that moves a source forward, if any. It
/// follows the review loop: export, then (for handwriting) suggest, then
/// submit, and once no page waits for review, compile. Folder paths are
/// quoted so the command can be pasted into a shell.
[[nodiscard]] std::optional<std::string> next_command(const SourceSummary& source);

/// Read sources, page review state, proposals, articles, and recovery work
/// without changing the project, including without running recovery.
[[nodiscard]] ProjectStatus read_project_status(const std::filesystem::path& project_root);

}  // namespace kc::status
