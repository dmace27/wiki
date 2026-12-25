#pragma once

#include "kc/extraction/adapters.hpp"
#include "kc/models/ollama_language_model.hpp"

#include <nlohmann/json_fwd.hpp>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace kc::service {

/// External boundaries, replaceable in tests so no real Poppler, OCR engine,
/// or Ollama server is needed. Empty members use the production versions.
struct Dependencies {
  std::shared_ptr<models::HttpClient> http;
  std::shared_ptr<extraction::CommandRunner> commands;
  std::function<std::unique_ptr<extraction::PdfAdapter>()> pdf;
  std::function<std::unique_ptr<extraction::OcrProvider>()> ocr;
  /// Where this build's SQL migrations live.
  std::optional<std::filesystem::path> migrations;
};

/// Answers the requests in apps/mac/ENGINE.md, which defines every method,
/// type, and error code. It holds no project state between requests.
///
/// Library errors are translated here: messages use the app's words, never
/// command-line hints. The original text travels in `error.detail`, which the
/// app does not show.
class Service {
 public:
  explicit Service(Dependencies dependencies = {});

  /// Answer one quick call. Every failure becomes an error response.
  [[nodiscard]] std::string call(std::string_view request) const noexcept;

  /// Run one long job. `emit` gets each event as it happens, always ending
  /// with one `done` or `error`. Returns whether the job finished.
  bool run(std::string_view method, std::string_view request,
           const std::function<void(const nlohmann::json&)>& emit) const;

 private:
  Dependencies dependencies_;
};

/// The migrations shipped with this build: `Contents/Resources/migrations`
/// when this code runs from inside an app bundle, otherwise the source tree's.
[[nodiscard]] std::filesystem::path bundled_migrations();

}  // namespace kc::service
