#include "concepts.hpp"

#include "kc/domain/concept.hpp"

#include <fstream>
#include <map>
#include <set>
#include <stdexcept>

namespace kc::service {
namespace {

std::filesystem::path concepts_path(const Project& project, const domain::SourceId& note) {
  return project.cache() / "app-concepts" / (note.value + ".json");
}

/// Two spellings of one concept share a key. Empty for an unusable old title.
std::string identity(const std::string& title) {
  try {
    return domain::concept_identity_key(title);
  } catch (const std::invalid_argument&) {
    return {};
  }
}

}  // namespace

std::optional<SavedConcepts> load_concepts(const Project& project, const domain::SourceId& note) {
  std::ifstream input(concepts_path(project, note));
  if (!input) return std::nullopt;
  const auto document = nlohmann::json::parse(input, nullptr, false);
  try {
    SavedConcepts saved{.list = compiler::parse_concept_list(document),
                        .complete = document.value("complete", false),
                        .skipped_pending_pages = document.contains("pending_review_pages") &&
                                                 !document.at("pending_review_pages").empty()};
    if (saved.list.source_id != note) return std::nullopt;
    return saved;
  } catch (const std::exception&) {
    return std::nullopt;  // Finding concepts again replaces it.
  }
}

void save_concepts(const Project& project, const compiler::ConceptDiscoveryResult& result) {
  replace_file(concepts_path(project, result.source_id), compiler::concept_list_json(result).dump(2) + "\n");
}

nlohmann::json concepts_json(storage::Database& database,
                             const std::vector<compiler::ConceptCandidate>& concepts) {
  std::map<std::string, std::pair<std::string, std::string>> articles;  // key -> ID, title
  Statement stored(database, "SELECT article_id, title FROM articles");
  while (stored.next()) articles.try_emplace(identity(stored.text(1)), stored.text(0), stored.text(1));
  std::set<std::string> waiting;
  Statement open(database,
                 "SELECT json_extract(payload_json, '$.article.title') FROM proposals "
                 "WHERE status IN ('pending', 'approved')");
  while (open.next()) waiting.insert(identity(open.text(0)));

  auto result = nlohmann::json::array();
  for (const auto& entry : concepts) {
    const auto key = identity(entry.title);
    nlohmann::json item{{"title", entry.title}, {"pages", entry.pages}, {"action", "create"}};
    if (const auto article = articles.find(key); article != articles.end()) {
      item["action"] = "update";
      item["article_id"] = article->second.first;
      item["title"] = article->second.second;
    }
    if (waiting.contains(key)) item["action"] = "waiting";
    result.push_back(std::move(item));
  }
  return result;
}

}  // namespace kc::service
