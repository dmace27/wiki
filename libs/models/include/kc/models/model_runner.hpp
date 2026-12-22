#pragma once

#include "kc/domain/types.hpp"
#include "kc/models/concept_discovery.hpp"
#include "kc/models/language_model.hpp"
#include "kc/models/ollama_language_model.hpp"
#include "kc/models/proposal_validator.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

namespace kc::models {

enum class ModelErrorKind { invalid_project, invalid_request, state_error };

class ModelError : public std::runtime_error {
 public:
  ModelError(ModelErrorKind kind, const std::string& message)
      : std::runtime_error(message), kind_(kind) {}

  [[nodiscard]] ModelErrorKind kind() const noexcept { return kind_; }

 private:
  ModelErrorKind kind_;
};

/// Durable result of one local model attempt.
struct ModelRunResult {
  domain::RunId run_id;
  domain::ModelRunStatus status{domain::ModelRunStatus::failed};
  std::optional<domain::ArticleProposal> proposal;
  std::vector<domain::ValidationIssue> issues;
};

/// Durable result of one concept-discovery attempt over a window of pages.
struct ConceptDiscoveryRunResult {
  domain::RunId run_id;
  domain::ModelRunStatus status{domain::ModelRunStatus::failed};
  std::vector<DiscoveredTitle> concepts;
  std::vector<domain::ValidationIssue> issues;
};

/// Loads model configuration, executes one provider request, validates it, and
/// records a redacted audit row.
///
/// This class intentionally stops before proposal creation. Part 2A owns the
/// transaction that turns a completed model result into a pending proposal.
class ModelRunner {
 public:
  /// Use the provider configured in `kc.json` and production libcurl HTTP.
  explicit ModelRunner(std::filesystem::path project_root);

  /// Use configured Ollama settings with an injectable HTTP implementation.
  ModelRunner(std::filesystem::path project_root,
              std::shared_ptr<HttpClient> http_client);

  /// Inject any LanguageModel while retaining normal validation and auditing.
  ModelRunner(std::filesystem::path project_root,
              std::unique_ptr<LanguageModel> language_model);

  [[nodiscard]] ModelRunResult generate_concept(
      const ProposalGenerationRequest& request);

  /// Ask the model which concepts a window of pages covers, strictly parse the
  /// reply, and record a redacted `model_runs` row with
  /// `concept_discovery_prompt_version`. Never creates proposals.
  [[nodiscard]] ConceptDiscoveryRunResult discover_concepts(
      const ConceptDiscoveryRequest& request);

  /// Name of the model that serves both kinds of request.
  [[nodiscard]] std::string_view model_name() const noexcept;

 private:
  std::filesystem::path project_root_;
  domain::ProjectConfig config_;
  std::unique_ptr<LanguageModel> language_model_;
  ProposalValidator validator_;
};

}  // namespace kc::models
