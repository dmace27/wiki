#pragma once

#include "kc/domain/types.hpp"
#include "kc/models/ollama_language_model.hpp"

#include <optional>
#include <string>
#include <vector>

namespace kc::service {

/// Names of the installed models, sorted, or nothing when Ollama is off.
/// Models that only make embeddings are left out: they cannot write or read.
[[nodiscard]] std::optional<std::vector<std::string>> installed_models(models::HttpClient& http,
                                                                       const domain::OllamaConfig& config);

/// Fail before a job starts, not after minutes of timeouts: throws
/// `model_unavailable` when Ollama is off or does not have `model`.
void require_model(models::HttpClient& http, const domain::OllamaConfig& config, const std::string& model);

/// Free the memory of the configured models. Only models Ollama reports as
/// loaded are touched, so this never loads one. Failures are ignored.
void release_models(models::HttpClient& http, const domain::OllamaConfig& config) noexcept;

}  // namespace kc::service
