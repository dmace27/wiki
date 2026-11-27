#pragma once

#include "kc/models/language_model.hpp"
#include "kc/models/proposal_validator.hpp"

#include <string_view>

namespace kc::models::detail {

/// Increment this whenever prompt wording or its schema contract changes.
inline constexpr std::string_view concept_prompt_version = "concept-v3";

/// IDs are one-based positions in this request-local catalog. Every quote is
/// sliced from the validated page text before the model is called.
using EvidenceCatalog = std::vector<domain::Citation>;
[[nodiscard]] EvidenceCatalog build_evidence_catalog(const ProposalGenerationRequest& request);

/// Expand only model-selected integer IDs. The ordinary proposal parser checks
/// the resulting document's complete shape and domain invariants.
[[nodiscard]] domain::ValidationResult resolve_evidence_ids(
    nlohmann::json& document, const EvidenceCatalog& catalog);

/// Build the deterministic prompt and fully self-contained response schema.
[[nodiscard]] LanguageModelRequest build_concept_prompt(
    const ProposalGenerationRequest& request, const EvidenceCatalog& catalog);

}  // namespace kc::models::detail
