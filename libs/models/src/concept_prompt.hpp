#pragma once

#include "kc/models/language_model.hpp"
#include "kc/models/proposal_validator.hpp"

#include <string_view>

namespace kc::models::detail {

/// Increment this whenever prompt wording or its schema contract changes.
inline constexpr std::string_view concept_prompt_version = "concept-v4";

/// IDs are one-based positions in this request-local catalog. Every quote is
/// sliced from the validated page text before the model is called.
using EvidenceCatalog = std::vector<domain::Citation>;
[[nodiscard]] EvidenceCatalog build_evidence_catalog(const ProposalGenerationRequest& request);

/// Expand only model-selected integer IDs. The ordinary proposal parser checks
/// the resulting document's complete shape and domain invariants.
[[nodiscard]] domain::ValidationResult resolve_evidence_ids(
    nlohmann::json& document, const EvidenceCatalog& catalog);

/// Remove evidence IDs that the model repeats in prose, such as "zero [1]." or
/// "Bayes' Law [1, 2],". Only IDs in the block's own citations are removed, so
/// no provenance is lost. Brackets that could be math or part of the sentence
/// are kept. Call this before resolve_evidence_ids replaces the IDs.
void strip_evidence_markers(nlohmann::json& document);

/// Models often write LaTeX inside JSON with one backslash. "\\frac" then
/// decodes as a form feed and "rac", and "\\neq" as a line break and "eq".
/// Restore such commands in headings, blocks, and related reasons: a form feed
/// or backspace before a letter anywhere, and a tab, line feed, or carriage
/// return before a letter inside `$...$`. Run on unvalidated output.
void restore_latex_commands(nlohmann::json& document);

/// Build the deterministic prompt and fully self-contained response schema.
[[nodiscard]] LanguageModelRequest build_concept_prompt(
    const ProposalGenerationRequest& request, const EvidenceCatalog& catalog);

}  // namespace kc::models::detail
