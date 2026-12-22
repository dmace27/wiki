// Deterministic parts of bulk concept discovery: page windows, the identity
// merge of model titles, and the editable concept-list file format.

#include "kc/compiler/compiler.hpp"

#include "kc/domain/concept.hpp"

#include <algorithm>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

namespace kc::compiler {
namespace {

/// Identifies a concept list so an unrelated JSON file is rejected clearly.
constexpr std::string_view concept_list_kind = "kc-concept-list";
constexpr int concept_list_version = 1;

std::vector<std::uint32_t> page_union(const std::vector<std::uint32_t>& left,
                                      const std::vector<std::uint32_t>& right) {
  std::set<std::uint32_t> pages(left.begin(), left.end());
  pages.insert(right.begin(), right.end());
  return {pages.begin(), pages.end()};
}

nlohmann::json optional_id(const auto& value) {
  return value ? nlohmann::json(value->value) : nlohmann::json(nullptr);
}

[[noreturn]] void invalid_list(const std::string& message) {
  throw CompilerError(CompilerErrorKind::validation_failed, "invalid concept list: " + message);
}

}  // namespace

std::string_view to_string(const ConceptAction value) {
  switch (value) {
    case ConceptAction::create:
      return "create";
    case ConceptAction::update:
      return "update";
    case ConceptAction::already_open:
      return "already_open";
  }
  return "create";
}

std::string_view to_string(const BulkCompileOutcome value) {
  switch (value) {
    case BulkCompileOutcome::proposed:
      return "proposed";
    case BulkCompileOutcome::already_open:
      return "already_open";
    case BulkCompileOutcome::failed:
      return "failed";
    case BulkCompileOutcome::not_attempted:
      return "not_attempted";
  }
  return "failed";
}

bool ConceptDiscoveryResult::complete() const {
  return std::ranges::all_of(windows, [](const DiscoveryWindow& window) {
    return window.status == domain::ModelRunStatus::completed;
  });
}

MergedConcepts merge_concept_candidates(const std::vector<models::DiscoveredTitle>& titles) {
  MergedConcepts merged;
  std::unordered_map<std::string, std::size_t> by_identity;
  std::unordered_map<std::string, std::size_t> by_slug;
  for (const auto& title : titles) {
    std::string display;
    std::string key;
    try {
      display = domain::normalize_concept_title(title.title);
      key = domain::concept_identity_key(display);
    } catch (const std::invalid_argument& error) {
      merged.skipped.push_back({title.title, error.what(), title.pages});
      continue;
    }
    if (const auto found = by_identity.find(key); found != by_identity.end()) {
      auto& existing = merged.concepts[found->second];
      existing.pages = page_union(existing.pages, title.pages);
      continue;
    }
    // Same policy as compile: distinct titles never share a slug, and nothing
    // is renamed automatically. The first spelling wins; the other is reported.
    const auto slug = domain::canonical_concept_slug(display);
    if (const auto found = by_slug.find(slug); found != by_slug.end()) {
      merged.skipped.push_back({display,
                                "slug '" + slug + "' collides with '" +
                                    merged.concepts[found->second].title + "'",
                                title.pages});
      continue;
    }
    by_identity.emplace(key, merged.concepts.size());
    by_slug.emplace(slug, merged.concepts.size());
    merged.concepts.push_back({display, page_union({}, title.pages)});
  }
  return merged;
}

std::vector<std::vector<models::DiscoveryPage>> discovery_windows(
    std::vector<models::DiscoveryPage> pages, const std::size_t budget) {
  std::vector<std::vector<models::DiscoveryPage>> windows;
  std::size_t used = 0;
  for (auto& page : pages) {
    if (windows.empty() || (used != 0U && used + page.text.size() > budget)) {
      windows.emplace_back();
      used = 0;
    }
    used += page.text.size();
    windows.back().push_back(std::move(page));
  }
  return windows;
}

nlohmann::json concept_list_json(const ConceptDiscoveryResult& result) {
  auto concepts = nlohmann::json::array();
  for (const auto& entry : result.concepts) {
    concepts.push_back({{"title", entry.title},
                        {"action", to_string(entry.action)},
                        {"article_id", optional_id(entry.article_id)},
                        {"open_proposal_id", optional_id(entry.open_proposal_id)},
                        {"pages", entry.pages}});
  }
  auto skipped = nlohmann::json::array();
  for (const auto& entry : result.skipped) {
    skipped.push_back({{"title", entry.title}, {"reason", entry.reason}, {"pages", entry.pages}});
  }
  auto windows = nlohmann::json::array();
  for (const auto& window : result.windows) {
    windows.push_back({{"pages", window.pages},
                       {"model_run_id", window.run_id.value},
                       {"status", window.status == domain::ModelRunStatus::completed ? "completed"
                                  : window.status == domain::ModelRunStatus::invalid_response
                                      ? "invalid_response"
                                      : "failed"},
                       {"error", window.error ? nlohmann::json(*window.error) : nlohmann::json(nullptr)}});
  }
  return {{"kind", concept_list_kind},
          {"version", concept_list_version},
          {"source_id", result.source_id.value},
          {"source_version_id", result.source_version_id.value},
          {"model", result.model},
          {"complete", result.complete()},
          {"eligible_page_count", result.eligible_page_count},
          {"pending_review_pages", result.pending_review_pages},
          {"windows", windows},
          {"concepts", concepts},
          {"skipped", skipped}};
}

ConceptList parse_concept_list(const nlohmann::json& document) {
  if (!document.is_object() || document.value("kind", "") != concept_list_kind) {
    invalid_list("not a kc concept list; write one with 'kc concepts SOURCE_ID --out FILE'");
  }
  const auto version = document.find("version");
  if (version == document.end() || !version->is_number_integer() ||
      version->get<std::int64_t>() != concept_list_version) {
    invalid_list("unsupported version");
  }
  for (const auto* field : {"source_id", "source_version_id"}) {
    if (!document.contains(field) || !document.at(field).is_string() ||
        document.at(field).get_ref<const std::string&>().empty()) {
      invalid_list(std::string(field) + " must be a nonempty string");
    }
  }
  const auto concepts = document.find("concepts");
  if (concepts == document.end() || !concepts->is_array()) {
    invalid_list("concepts must be an array");
  }

  ConceptList list{.source_id = {document.at("source_id").get<std::string>()},
                   .source_version_id = {document.at("source_version_id").get<std::string>()}};
  std::set<std::string> seen;
  for (std::size_t index = 0; index < concepts->size(); ++index) {
    const auto& item = concepts->at(index);
    const auto where = "concepts[" + std::to_string(index) + "]";
    if (!item.is_object() || !item.contains("title") || !item.at("title").is_string()) {
      invalid_list(where + " needs a string title");
    }
    const auto& pages = item.contains("pages") ? item.at("pages") : nlohmann::json();
    if (!pages.is_array() || pages.empty()) {
      invalid_list(where + " needs a nonempty pages array");
    }
    ConceptCandidate candidate{.title = item.at("title").get<std::string>()};
    std::set<std::uint32_t> numbers;
    for (const auto& page : pages) {
      if (!page.is_number_integer() || page.get<std::int64_t>() < 1 ||
          page.get<std::int64_t>() > std::numeric_limits<std::uint32_t>::max()) {
        invalid_list(where + " has a page that is not a positive integer");
      }
      numbers.insert(static_cast<std::uint32_t>(page.get<std::int64_t>()));
    }
    candidate.pages.assign(numbers.begin(), numbers.end());
    // A hand-edited list can repeat a concept; compiling it twice would
    // supersede the first proposal, so refuse rather than guess.
    try {
      if (!seen.insert(domain::concept_identity_key(candidate.title)).second) {
        invalid_list(where + " repeats concept '" + candidate.title + "'");
      }
    } catch (const std::invalid_argument&) {
      // Compile reports the invalid title for this concept alone.
    }
    list.concepts.push_back(std::move(candidate));
  }
  return list;
}

}  // namespace kc::compiler
