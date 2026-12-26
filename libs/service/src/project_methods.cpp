#include "methods.hpp"

#include "ollama.hpp"
#include "suggestions.hpp"

#include "kc/domain/json.hpp"
#include "kc/domain/path.hpp"
#include "kc/status/doctor.hpp"
#include "kc/status/project_status.hpp"
#include "kc/storage/file_operation.hpp"
#include "kc/storage/project_initializer.hpp"

#include "concepts.hpp"

#include <fstream>
#include <map>

namespace kc::service {
namespace {

Json status_json(const Project& project) {
  const auto status = status::read_project_status(project.root);
  auto database = project.read_state();
  auto notes = Json::array();
  for (const auto& source : status.sources) {
    std::size_t without_suggestion = 0;
    if (source.pending_review_pages + source.failed_pages != 0U) {
      const NoteVersion note{.id = source.source_id, .version = source.latest_version_id};
      without_suggestion =
          count_without_suggestion(project, note, read_pages(database, note.version));
    }
    // A cancelled conversion still has the old typed pages on disk. Offer
    // Read again after reopening, just as notes.read would start over.
    // A CLI import can also set this flag after review. In that case
    // notes.read refuses conversion, so keep the checked pages accessible.
    const bool conversion_pending = source.handwritten && source.page_count != 0U &&
        Statement(database, "SELECT 1 FROM source_pages WHERE source_version_id = ? "
                            "AND is_current = 1 GROUP BY source_version_id "
                            "HAVING MIN(force_ocr) = 0 AND MAX(text_status = 'reviewed') = 0",
                  {source.latest_version_id.value}).next();
    const auto concepts = load_concepts(project, source.source_id);
    notes.push_back({{"note_id", source.source_id.value},
                     {"name", note_name(source.display_name)},
                     {"kind", domain::to_string(source.source_kind)},
                     {"handwritten", source.handwritten},
                     {"was_read", source.page_count != 0U && !conversion_pending},
                     {"pages",
                      {{"total", source.page_count},
                       {"ready", source.ready_pages},
                       {"to_check", source.pending_review_pages},
                       {"failed", source.failed_pages},
                       {"blank", source.blank_pages}}},
                     {"without_suggestion", without_suggestion},
                     // An outdated list can't be written from, so it doesn't count.
                     {"concepts_found",
                      concepts && concepts->list.source_version_id == source.latest_version_id}});
  }
  auto new_articles = Json::array();
  for (const auto& proposal : status.open_proposals) {
    new_articles.push_back({{"proposal_id", proposal.proposal_id.value},
                            {"title", proposal.title},
                            {"is_update", proposal.operation == domain::ProposalOperation::update_article},
                            {"created_at", proposal.created_at}});
  }
  auto articles = Json::array();
  for (const auto& article : status.articles) {
    articles.push_back({{"article_id", article.article_id.value},
                        {"title", article.title},
                        {"path", domain::path_to_utf8(project.root / article.vault_path)},
                        {"updated_at", article.updated_at}});
  }
  return {{"project_root", domain::path_to_utf8(project.root)},
          {"vault_path", domain::path_to_utf8(project.vault())},
          // A read in progress also counts as open work in the library, but
          // only an interrupted vault write needs recovery.
          {"needs_recovery", status.recovery.interrupted_operations != 0U},
          {"notes", std::move(notes)},
          {"new_articles", std::move(new_articles)},
          {"articles", std::move(articles)}};
}

/// Finish or undo work a crash interrupted. If an article was edited in the
/// meantime, the user's version wins and kc's is archived in the cache: the
/// app has no way to ask, and this never loses either version.
void recover(const Project& project) {
  const auto state = project.root / project.config.paths.state;
  try {
    const storage::Database database(state);
  } catch (const storage::StorageError& error) {
    if (std::string_view(error.what()).find("recovery found newer user bytes") == std::string_view::npos) {
      throw;
    }
    storage::keep_recovery_conflicts(project.root);
    const storage::Database database(state);
  }
}

Json settings_json(const Project& project, models::HttpClient& http) {
  const auto& ollama = project.config.providers.llm.ollama;
  const auto installed = installed_models(http, ollama);
  return {{"write_model", ollama.model},
          {"page_model", ollama.vision_model},
          {"installed_models", installed.value_or(std::vector<std::string>{})},
          {"ollama_running", installed.has_value()}};
}

/// One health check in the app's words. `kc doctor` speaks to CLI users.
struct HealthText {
  std::string name;
  std::string good;
  std::string bad;
  std::string hint;
};

std::map<std::string, HealthText> health_texts(const domain::ProviderConfig& providers) {
  const auto& models = providers.llm.ollama;
  return {
      {"config", {"Project settings", "OK", "kc.json can't be read", "Fix kc.json, or open another folder."}},
      {"paths", {"Project folders", "OK", "A folder is missing or can't be changed",
                 "Open the project again. If that doesn't help, check the folder's permissions."}},
      {"sqlite", {"Project data", "OK", "The project's data is damaged or can't be read",
                  "Bring the project folder back from a backup."}},
      {"schema", {"Project version", "Up to date", "The project and the app don't match",
                  "Open the project again. If that doesn't help, update the app."}},
      {"poppler", {"Poppler", "Installed", "Not installed, so PDFs can't be read", "Run: brew install poppler"}},
      {"ocr", {"Tesseract", "Installed", "Not installed, so scanned typed pages can't be read",
               "Run: brew install tesseract"}},
      {"handwriting_ocr", {"Handwriting", "Built into macOS", "Not available on this Mac",
                           "Update to macOS 13 or later."}},
      {"model", {"Writing model", models.model, models.model + " isn't installed",
                 "Run: ollama pull " + models.model}},
      {"vision_model", {"Page model", models.vision_model, models.vision_model + " isn't installed",
                        "Run: ollama pull " + models.vision_model}},
      {"recovery", {"Interrupted work", "None", "Some work was interrupted", "Open the project again."}},
  };
}

}  // namespace

Json open_project(const Request& request) {
  if (request.flag("create")) {
    // An existing project with unreadable settings gets its own message, and
    // initializing never replaces those settings.
    std::error_code error;
    if (std::filesystem::exists(request.folder / "kc.json", error)) {
      static_cast<void>(load_project(request.folder));
    }
    static_cast<void>(storage::initialize_project(
        {.project_root = request.folder, .migration_directory = request.migrations()}));
  }
  const auto project = request.project();
  recover(project);
  return {{"status", status_json(project)}};
}

Json project_status(const Request& request) { return status_json(request.project()); }

Json project_health(const Request& request) {
  const auto report = status::run_doctor({.project_root = request.folder,
                                          .migration_directory = request.migrations(),
                                          .probes = {.commands = request.dependencies.commands,
                                                     .http = request.dependencies.http}});
  domain::ProviderConfig providers;
  try {
    providers = load_project(request.folder).config.providers;
  } catch (const ServiceError&) {
    // The report says so; the other checks use the default settings.
  }
  const auto texts = health_texts(providers);
  auto checks = Json::array();
  for (const auto& check : report.checks) {
    const auto found = texts.find(check.name);
    if (found == texts.end()) continue;
    const auto& text = found->second;
    Json item{{"name", text.name}, {"outcome", status::to_string(check.outcome)}, {"detail", text.good}, {"hint", ""}};
    if (check.outcome == status::CheckOutcome::skipped) {
      item["detail"] = "Not checked";
    } else if (check.outcome != status::CheckOutcome::ok) {
      item["detail"] = text.bad;
      item["hint"] = text.hint;
      if (check.detail.find("could not reach Ollama") != std::string::npos) {
        item["detail"] = "Ollama isn't running";
        item["hint"] = "Open Ollama.";
      } else if (check.detail.find("returned HTTP") != std::string::npos) {
        item["detail"] = "Ollama answered with an error";
        item["hint"] = "Quit Ollama and open it again.";
      }
    }
    checks.push_back(std::move(item));
  }
  return {{"checks", std::move(checks)}};
}

Json project_settings(const Request& request) { return settings_json(request.project(), request.http()); }

Json save_settings(const Request& request) {
  const auto project = request.project();
  const auto write_model = request.text("write_model");
  const auto page_model = request.text("page_model");
  if (write_model.empty() || page_model.empty()) {
    throw ServiceError(Code::invalid_input, "Choose a model for writing and one for reading pages.");
  }
  const auto path = project.root / "kc.json";
  // Edit the document, not the parsed settings, so keys keep their place and
  // values this app doesn't know about survive.
  nlohmann::ordered_json document;
  {
    std::ifstream input(path);
    document = nlohmann::ordered_json::parse(input);
  }
  auto& ollama = document.at("providers").at("llm").at("ollama");
  ollama["model"] = write_model;
  ollama["vision_model"] = page_model;
  const auto content = document.dump(2) + "\n";
  if (!domain::parse_project_config(Json::parse(content))) {
    throw ServiceError(Code::invalid_input, "That model name can't be used.");
  }
  replace_file(path, content);
  return settings_json(load_project(project.root), request.http());
}

Json release_models(const Request& request) {
  release_models(request.http(), load_project(request.folder).config.providers.llm.ollama);
  return Json::object();
}

}  // namespace kc::service
