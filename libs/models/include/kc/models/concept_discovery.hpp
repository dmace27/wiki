#pragma once

#include "kc/domain/json.hpp"
#include "kc/domain/types.hpp"
#include "kc/models/language_model.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace kc::models {

/// Recorded in `model_runs.prompt_version` for every discovery request.
/// Change it whenever the wording or schema in `concept_discovery.cpp` changes.
inline constexpr std::string_view concept_discovery_prompt_version = "concept-discovery-v1";

/// One reviewed page shown to the model while it lists concepts.
struct DiscoveryPage {
  std::uint32_t page_number{1};
  std::string text;
};

/// Everything one discovery request needs. Like `ProposalGenerationRequest`,
/// it carries no paths or write capability.
struct ConceptDiscoveryRequest {
  /// Consecutive eligible pages of one source, in page order.
  std::vector<DiscoveryPage> pages;
  /// Titles of existing articles and open proposals. The model is asked to
  /// reuse one exactly when it names the same concept, so the deterministic
  /// identity merge can match it.
  std::vector<std::string> known_titles;
};

/// One untrusted concept as the model named it. The title is not yet
/// normalized or checked against the portable-title rules; the compiler does
/// that while merging.
struct DiscoveredTitle {
  std::string title;
  /// Sorted, unique, and limited to pages in the request.
  std::vector<std::uint32_t> pages;
};

/// Build the deterministic prompt and its self-contained JSON schema.
[[nodiscard]] LanguageModelRequest build_concept_discovery_prompt(
    const ConceptDiscoveryRequest& request);

/// Strictly parse a discovery reply. Unknown keys, wrong types, empty titles,
/// and page numbers outside the request are rejected, so a reply that ignored
/// the schema never contributes concepts.
[[nodiscard]] domain::ParseResult<std::vector<DiscoveredTitle>> parse_concept_discovery_response(
    std::string_view content, const ConceptDiscoveryRequest& request);

}  // namespace kc::models
