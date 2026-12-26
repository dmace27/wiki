#pragma once
#include "kc/vault/vault_writer.hpp"
#include <nlohmann/json.hpp>
#include <vector>

namespace kc::source_import { class RetainedFiles; }

namespace kc::vault {
/// Complete inspection result. Invalid proposals expose issues without
/// authorizing a write; absent before/after content is represented by null.
struct ArticlePreview {
  domain::ProposalId proposal_id;
  std::optional<domain::ArticleId> article_id;
  std::filesystem::path destination;
  bool valid{false};
  bool untracked_collision{false};
  bool allow_overwrite_user_file{false};
  std::optional<std::string> before;
  std::optional<std::string> after;
  std::string diff;
  std::string token;
  std::vector<domain::ValidationIssue> issues;
  std::optional<bool> matches_approval;
};

/// Every pending proposal, split into the approvable batch and the rest.
struct BatchPreview {
  /// Valid previews, ordered by proposal ID. Approving the batch approves
  /// exactly these, each with its own preview token.
  std::vector<ArticlePreview> proposals;
  /// Pending proposals that cannot be approved now (invalid, colliding, or
  /// stale), each with at least one issue. They need individual attention.
  std::vector<ArticlePreview> excluded;
  /// `batch_token(proposals)`, or empty when nothing can be approved.
  std::string token;
};

/// SHA-256 over the canonical JSON
/// `{"kind":"kc-batch-approval-v1","items":[{"proposal_id","preview_sha256"}...]}`
/// with items in proposal ID order. It binds the exact set of proposals and
/// each one's exact rendering, so any added, removed, or changed proposal
/// changes the token.
[[nodiscard]] std::string batch_token(const std::vector<ArticlePreview>& proposals);

/// Read-only preview service. Rendering is pure and shared with apply; previews
/// do not copy sources, make backups, alter proposal state, or write the vault.
class PreviewService {
 public:
  explicit PreviewService(std::filesystem::path root);
  [[nodiscard]] ArticlePreview preview(const domain::ProposalId& proposal_id,
                                       const ApplyOptions& options = {}) const;
  /// Reuse verification only within the enclosing read operation.
  [[nodiscard]] ArticlePreview preview(
      const domain::ProposalId& proposal_id, const ApplyOptions& options,
      source_import::RetainedFiles& files) const;
  /// Preview every pending proposal in one read transaction. Batches never
  /// carry `allow_overwrite_user_file`; a collision is excluded instead.
  [[nodiscard]] BatchPreview preview_pending() const;
 private:
  std::filesystem::path root_;
  domain::ProjectConfig config_;
};
[[nodiscard]] nlohmann::json preview_json(const ArticlePreview& preview);
[[nodiscard]] nlohmann::json batch_preview_json(const BatchPreview& batch);
}  // namespace kc::vault
