#pragma once

#include "kc/domain/types.hpp"

#include <string>
#include <vector>

namespace kc::models {

/// A concept that already has an article, or a proposal awaiting review, which
/// the new article may link to. Aliases come from the article's frontmatter.
struct KnownConcept {
  std::string title;
  std::vector<std::string> aliases;
};

/// Evidence and target identity supplied to the generic concept model prompt.
struct ProposalGenerationRequest {
  std::string concept_title;
  domain::ProposalOperation operation{
      domain::ProposalOperation::create_article};
  std::optional<domain::ArticleId> article_id;
  // Compiler-resolved slug preserves historical identity during updates.
  std::optional<std::string> concept_slug;
  std::vector<domain::ExtractedPage> pages;
  /// Additions are reconciled with approved content after model validation.
  bool additive_update{false};
  /// Other concepts the model may choose as related concepts. Excludes the
  /// target itself. See docs/CONCEPT_IDENTITY.md, "Links between articles".
  std::vector<KnownConcept> known_concepts;
};

/// Semantic checks that require both model output and its evidence pages.
///
/// Domain parsing validates JSON shape and local field invariants. This class
/// completes the trust boundary by checking citation existence, offsets, and
/// normalized quotes against the exact text sent to the model.
class ProposalValidator {
 public:
  [[nodiscard]] domain::ValidationResult validate_request(
      const ProposalGenerationRequest& request) const;

  [[nodiscard]] domain::ValidationResult validate_response(
      const domain::ArticleProposal& proposal,
      const ProposalGenerationRequest& request) const;
};

}  // namespace kc::models
