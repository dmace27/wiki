#pragma once

#include "errors.hpp"
#include "project.hpp"

#include "kc/service/service.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace kc::service {

using Json = nlohmann::json;

/// One request's folder, parameters, and access to the outside world.
struct Request {
  std::filesystem::path folder;
  Json params;
  const Dependencies& dependencies;

  /// Load the project and refuse one that needs setup first.
  [[nodiscard]] Project project() const;
  [[nodiscard]] std::filesystem::path migrations() const;
  [[nodiscard]] models::HttpClient& http() const { return *dependencies.http; }

  // Required parameters. A missing or mistyped one is a mistake in the app,
  // reported as `invalid_input`.
  [[nodiscard]] std::string text(const char* name) const;
  [[nodiscard]] bool flag(const char* name) const;  ///< False when absent.
  [[nodiscard]] std::uint32_t number(const char* name) const;
  [[nodiscard]] std::vector<std::string> texts(const char* name) const;
};

using Emit = std::function<void(const Json&)>;

Json open_project(const Request& request);
Json project_status(const Request& request);
Json project_health(const Request& request);
Json project_settings(const Request& request);
Json save_settings(const Request& request);
Json release_models(const Request& request);

Json import_notes(const Request& request);
Json note_pages(const Request& request);
Json save_page(const Request& request);
Json note_concepts(const Request& request);
Json show_page(const Request& request);

Json new_articles(const Request& request);
Json add_articles(const Request& request);
Json discard_article(const Request& request);
Json read_article(const Request& request);
Json search_articles(const Request& request);
Json article_history(const Request& request);
Json restore_preview(const Request& request);
Json restore_article(const Request& request);
Json check_vault(const Request& request);
Json reindex_vault(const Request& request);

// Long jobs report through `emit` and return the final result.
Json read_note(const Request& request, const Emit& emit);
Json suggest_pages(const Request& request, const Emit& emit);
Json find_concepts(const Request& request, const Emit& emit);
Json write_articles(const Request& request, const Emit& emit);

}  // namespace kc::service
