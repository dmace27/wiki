#include "ollama.hpp"

#include "errors.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>

namespace kc::service {
namespace {

/// Ollama answers these requests at once when it runs at all.
constexpr std::uint32_t quick_timeout_seconds = 3;

std::string endpoint(const domain::OllamaConfig& config, const std::string_view path) {
  auto url = config.base_url;
  while (url.ends_with('/')) url.pop_back();
  return url + std::string(path);
}

bool succeeded(const models::HttpResponse& response) {
  return response.status_code >= 200 && response.status_code < 300;
}

/// Ollama lists "llama3" as "llama3:latest".
std::string full_name(const std::string& model) {
  return model.find(':') == std::string::npos ? model + ":latest" : model;
}

/// The model entries of `/api/tags` or `/api/ps`, or nothing without Ollama.
std::optional<nlohmann::json> list_models(models::HttpClient& http, const domain::OllamaConfig& config,
                                          const std::string_view path) {
  try {
    const auto response =
        http.get({.url = endpoint(config, path), .json_body = {}, .timeout_seconds = quick_timeout_seconds});
    if (!succeeded(response)) return std::nullopt;
    auto document = nlohmann::json::parse(response.body, nullptr, false);
    if (!document.is_object() || !document.contains("models") || !document["models"].is_array()) {
      return std::nullopt;
    }
    return document["models"];
  } catch (const models::HttpError&) {
    return std::nullopt;
  }
}

}  // namespace

std::optional<std::vector<std::string>> installed_models(models::HttpClient& http,
                                                         const domain::OllamaConfig& config) {
  const auto listed = list_models(http, config, "/api/tags");
  if (!listed) return std::nullopt;
  std::vector<std::string> names;
  for (const auto& model : *listed) {
    if (!model.is_object() || !model.contains("name") || !model["name"].is_string()) continue;
    const auto details = model.value("details", nlohmann::json::object());
    const auto family = details.is_object() && details.contains("family") && details["family"].is_string()
                            ? details["family"].get<std::string>()
                            : std::string();
    if (family.ends_with("bert")) continue;
    names.push_back(model["name"].get<std::string>());
  }
  std::ranges::sort(names);
  return names;
}

void require_model(models::HttpClient& http, const domain::OllamaConfig& config, const std::string& model) {
  models::HttpResponse response;
  try {
    response = http.post_json({.url = endpoint(config, "/api/show"),
                               .json_body = nlohmann::json{{"model", model}}.dump(),
                               .timeout_seconds = quick_timeout_seconds});
  } catch (const models::HttpError& error) {
    throw ServiceError(Code::model_unavailable, "Ollama isn't running. Open it, then try again.",
                       error.what());
  }
  if (response.status_code == 404) {
    throw ServiceError(Code::model_unavailable,
                       "The model " + model + " isn't installed. Choose another one in Settings, or run: "
                       "ollama pull " + model);
  }
}

void release_models(models::HttpClient& http, const domain::OllamaConfig& config) noexcept {
  try {
    const auto loaded = list_models(http, config, "/api/ps");
    if (!loaded) return;
    for (const auto& entry : *loaded) {
      if (!entry.is_object() || !entry.contains("name") || !entry["name"].is_string()) continue;
      const auto name = entry["name"].get<std::string>();
      if (name != full_name(config.model) && name != full_name(config.vision_model)) continue;
      // An empty request with keep_alive 0 is Ollama's way to unload a model.
      static_cast<void>(http.post_json({.url = endpoint(config, "/api/generate"),
                                        .json_body = nlohmann::json{{"model", name}, {"keep_alive", 0}}.dump(),
                                        .timeout_seconds = quick_timeout_seconds}));
    }
  } catch (...) {
    // Ollama unloads idle models by itself after a few minutes.
  }
}

}  // namespace kc::service
