#pragma once

#include "kc/domain/types.hpp"
#include "kc/storage/file_operation.hpp"

#include <filesystem>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace kc::vault {
struct ArticlePreview;

/// Stable failure categories used by the CLI to honor its documented exits.
enum class VaultErrorKind {
  invalid_project,
  proposal_not_found,
  invalid_proposal_state,
  validation_failed,
  unsafe_write,
  state_error,
};

/// A classified approval or vault-write failure.
class VaultError : public std::runtime_error {
public:
  VaultError(VaultErrorKind kind, const std::string &message)
      : std::runtime_error(message), kind_(kind) {}

  [[nodiscard]] VaultErrorKind kind() const noexcept { return kind_; }

private:
  VaultErrorKind kind_;
};

/// Explicitly dangerous options are opt-in and default to preserving files.
struct ApplyOptions {
  /// Permit a create proposal to replace a colliding file that is not tracked
  /// as an article. The previous bytes are still backed up first.
  bool allow_overwrite_user_file{false};
};

/// Durable identifiers and paths produced by one successful application.
struct ApplyResult {
  domain::RunId apply_run_id;
  domain::ProposalId proposal_id;
  domain::ArticleId article_id;
  /// Project-relative path to the written Markdown article.
  std::filesystem::path vault_path;
  /// Project-relative recovery copy, absent when the article was newly created.
  std::optional<std::filesystem::path> backup_path;
  domain::Sha256 content_sha256;
};

/// What `apply_approved` did with one approved proposal.
enum class BatchApplyOutcome {
  applied,        ///< Written atomically, with its own journal and backup.
  failed,         ///< Refused or failed; see `error`. Later ones were not tried.
  skipped,        ///< Approved with overwrite consent, which a batch never gives.
  not_attempted,  ///< An earlier proposal failed, so this one was left approved.
};
[[nodiscard]] std::string_view to_string(BatchApplyOutcome value);

struct BatchApplyItem {
  domain::ProposalId proposal_id;
  BatchApplyOutcome outcome{BatchApplyOutcome::not_attempted};
  std::optional<ApplyResult> result;
  std::optional<VaultErrorKind> error_kind;
  std::string error;
};

/// Review and safely apply structured article proposals.
///
/// VaultWriter is the only MVP component with a vault-writing capability. It
/// requires an approved proposal, copies cited immutable sources, replaces
/// only its configured managed region, writes through a temporary sibling,
/// records recovery/audit state, and indexes only the committed new content.
class VaultWriter {
public:
  explicit VaultWriter(std::filesystem::path project_root,
                       storage::DurableObserver observer = {});

  [[nodiscard]] ArticlePreview preview(const domain::ProposalId& proposal_id,
                                       const ApplyOptions& options = {}) const;

  /// Approve exactly the inspected preview token without changing the vault.
  /// Collision consent must match preview and apply; missing/stale tokens fail.
  void approve(const domain::ProposalId &proposal_id,
               const std::string& preview_token = {}, const ApplyOptions& options = {});

  /// Approve every proposal in the inspected batch, in one transaction. The
  /// batch is rebuilt first; if its token differs from `batch_token`, because
  /// a proposal was added, removed, or changed, nothing is approved. Each
  /// proposal records its own preview token, exactly as single approval does.
  /// Returns the approved IDs in order.
  [[nodiscard]] std::vector<domain::ProposalId> approve_pending(const std::string& batch_token);

  /// Apply every approved proposal in proposal ID order, one at a time through
  /// `apply`. Each article is atomic and recoverable on its own; the batch is
  /// not one cross-file transaction. Stops at the first failure so it never
  /// adds work on top of an interrupted or refused apply; a rerun continues.
  [[nodiscard]] std::vector<BatchApplyItem> apply_approved(
      const std::function<void(const BatchApplyItem&)>& on_item = {});

  /// Apply an approved proposal and return its durable audit information.
  [[nodiscard]] ApplyResult apply(const domain::ProposalId &proposal_id,
                                  const ApplyOptions &options = {});

  /// Report retained legacy/unowned artifacts without guessing ownership.
  [[nodiscard]] nlohmann::json recovery_inventory() const;

  /// Post-apply history, with explicit active revision and exact snapshots.
  [[nodiscard]] nlohmann::json history(const std::optional<domain::ArticleId>& article = std::nullopt) const;
  /// Read-only restore inspection; token binds target revision and current bytes.
  [[nodiscard]] nlohmann::json restore_preview(const domain::RunId& apply_run_id) const;
  /// Restore the inspected historical Markdown, normalized citations, active
  /// audit pointer and FTS together through the same durable file protocol.
  [[nodiscard]] domain::RunId restore(const domain::RunId& apply_run_id,
                                     const std::string& preview_token);

private:
  std::filesystem::path project_root_;
  domain::ProjectConfig config_;
  storage::DurableObserver observer_;
};

} // namespace kc::vault
