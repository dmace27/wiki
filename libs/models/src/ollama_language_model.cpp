#include "kc/models/ollama_language_model.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace kc::models {
namespace {

std::string chat_endpoint(std::string base_url) {
  if ((!base_url.starts_with("http://") &&
       !base_url.starts_with("https://")) ||
      base_url.find('@') != std::string::npos) {
    throw ModelAdapterError(
        "Ollama base URL must be HTTP(S) and must not contain credentials");
  }
  while (base_url.ends_with('/')) {
    base_url.pop_back();
  }
  const auto authority = base_url.find("://") + 3U;
  if (authority >= base_url.size()) {
    throw ModelAdapterError("Ollama base URL must include a host");
  }
  return base_url + "/api/chat";
}

/// Encode image bytes for Ollama's `images` field (RFC 4648, padded).
std::string base64(const std::string_view bytes) {
  constexpr std::string_view alphabet =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string encoded;
  encoded.reserve((bytes.size() + 2U) / 3U * 4U);
  for (std::size_t start = 0; start < bytes.size(); start += 3U) {
    const auto group = bytes.substr(start, 3U);
    std::uint32_t bits = 0;
    for (std::size_t index = 0; index < 3U; ++index) {
      bits = bits << 8U |
             (index < group.size() ? static_cast<unsigned char>(group[index]) : 0U);
    }
    for (std::size_t index = 0; index < 4U; ++index) {
      encoded.push_back(index <= group.size() ? alphabet[bits >> (18U - 6U * index) & 63U] : '=');
    }
  }
  return encoded;
}

}  // namespace

OllamaLanguageModel::OllamaLanguageModel(
    domain::OllamaConfig config, std::shared_ptr<HttpClient> http_client)
    : config_(std::move(config)), http_client_(std::move(http_client)) {
  if (!http_client_) {
    throw ModelAdapterError("Ollama adapter requires an HTTP client");
  }
  if (config_.model.empty() || config_.timeout_seconds == 0U) {
    throw ModelAdapterError("Ollama model settings are incomplete");
  }
  // Validate eagerly so a malformed project URL fails before any model run.
  static_cast<void>(chat_endpoint(config_.base_url));
}

std::string_view OllamaLanguageModel::provider_name() const noexcept {
  return "ollama";
}

std::string_view OllamaLanguageModel::model_name() const noexcept {
  return config_.model;
}

LanguageModelResponse OllamaLanguageModel::generate(
    const LanguageModelRequest& request) {
  // Ollama's native chat endpoint accepts a JSON Schema in `format`. Streaming
  // is disabled because one complete JSON envelope is simpler and safer to
  // validate than a sequence of partial fragments.
  nlohmann::json body{
      {"model", config_.model},
      {"messages",
       {{{"role", "system"}, {"content", request.system_prompt}},
        {{"role", "user"}, {"content", request.user_prompt}}}},
      {"stream", false},
      {"options", {{"temperature", 0}}}};
  if (!request.response_schema.is_null()) body["format"] = request.response_schema;
  if (!request.images.empty()) {
    auto images = nlohmann::json::array();
    for (const auto& image : request.images) images.push_back(base64(image));
    body["messages"][1]["images"] = std::move(images);
    // Reading a page needs no reasoning phase, which would multiply its time.
    body["think"] = false;
    // Reserve room for the image, and stop a reply that loops on one line.
    body["options"]["num_ctx"] = 16384;
    body["options"]["num_predict"] = 4096;
  }

  HttpResponse response;
  try {
    response = http_client_->post_json(
        {.url = chat_endpoint(config_.base_url),
         .json_body = body.dump(),
         .timeout_seconds = config_.timeout_seconds});
  } catch (const HttpError&) {
    // Do not propagate transport details, response bodies, URLs, or headers.
    throw ModelAdapterError("Ollama HTTP request failed");
  }

  if (response.status_code < 200L || response.status_code >= 300L) {
    // Ollama error bodies may contain local model or infrastructure details;
    // only the numeric status is safe for the immediate caller.
    throw ModelAdapterError(
        "Ollama returned HTTP status " +
        std::to_string(response.status_code));
  }

  try {
    const auto envelope = nlohmann::json::parse(response.body);
    if (!envelope.is_object() || !envelope.value("done", false) ||
        !envelope.contains("message") ||
        !envelope.at("message").is_object() ||
        !envelope.at("message").contains("content") ||
        !envelope.at("message").at("content").is_string()) {
      throw ModelAdapterError("Ollama returned an incomplete response envelope");
    }
    // Cut-off JSON fails its later validation, but cut-off plain text would
    // look like a complete reply, so refuse it here.
    if (request.response_schema.is_null() && envelope.value("done_reason", "") == "length") {
      throw ModelAdapterError("Ollama reply was cut off at the length limit");
    }
    return {envelope.at("message").at("content").get<std::string>()};
  } catch (const nlohmann::json::exception&) {
    throw ModelAdapterError("Ollama returned a malformed response envelope");
  }
}

}  // namespace kc::models
