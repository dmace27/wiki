#include "kc/models/proposal_validator.hpp"

#include "kc/models/concept.hpp"
#include "kc/domain/id.hpp"

#include <algorithm>
#include <cctype>
#include <regex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace kc::models {
namespace {

void add_issue(domain::ValidationResult& result, std::string path,
               std::string message) {
  result.issues.push_back({std::move(path), std::move(message)});
}

void append_issues(domain::ValidationResult& target,
                   domain::ValidationResult source,
                   const std::string_view prefix) {
  for (auto& issue : source.issues) {
    issue.path = std::string(prefix) + issue.path;
    target.issues.push_back(std::move(issue));
  }
}

/// Collapse ASCII whitespace and trim both ends for citation comparison.
std::string normalize_whitespace(const std::string_view text) {
  std::string normalized;
  normalized.reserve(text.size());
  bool pending_space = false;
  for (const auto character : text) {
    if (std::isspace(static_cast<unsigned char>(character))) {
      pending_space = !normalized.empty();
      continue;
    }
    if (pending_space) {
      normalized.push_back(' ');
      pending_space = false;
    }
    normalized.push_back(character);
  }
  return normalized;
}

using PageIndex =
    std::unordered_map<std::string, const domain::ExtractedPage*>;

void validate_citation(const domain::Citation& citation,
                       const std::string& path, const PageIndex& pages,
                       domain::ValidationResult& result) {
  const auto found = pages.find(citation.page_id.value);
  if (found == pages.end()) {
    add_issue(result, path + "/page_id",
              "must reference a page supplied to the model");
    return;
  }

  const auto& page_text = found->second->text;
  if (citation.start_char >= citation.end_char ||
      citation.end_char > page_text.size()) {
    add_issue(result, path,
              "citation offsets must be within the referenced page text");
    return;
  }

  const auto cited_text = page_text.substr(
      citation.start_char, citation.end_char - citation.start_char);
  if (normalize_whitespace(cited_text) !=
      normalize_whitespace(citation.quote)) {
    add_issue(result, path + "/quote",
              "must match the normalized referenced page substring");
  }
}

}  // namespace

domain::ValidationResult ProposalValidator::validate_request(
    const ProposalGenerationRequest& request) const {
  domain::ValidationResult result;
  try {
    static_cast<void>(domain::normalize_concept_title(request.concept_title));
    static_cast<void>(domain::concept_filename(request.concept_title));
    if (request.concept_slug &&
        request.operation == domain::ProposalOperation::create_article &&
        *request.concept_slug != canonical_concept_slug(request.concept_title)) {
      add_issue(result, "/concept_slug", "must be canonical for a create request");
    }
  } catch (const std::invalid_argument& error) {
    add_issue(result, "/concept", error.what());
  }
  if (request.concept_slug &&
      !std::regex_match(*request.concept_slug,
                        std::regex("^[a-z0-9]+(?:-[a-z0-9]+)*$"))) {
    add_issue(result, "/concept_slug", "must be a lowercase kebab-case slug");
  }
  if (request.pages.empty()) {
    add_issue(result, "/pages", "must contain at least one evidence page");
  }

  if (request.operation == domain::ProposalOperation::create_article &&
      request.article_id) {
    add_issue(result, "/article_id",
              "must be absent for a create_article request");
  }
  if (domain::to_string(request.operation).empty()) {
    add_issue(result, "/operation", "must be a supported operation");
  }
  if (request.operation == domain::ProposalOperation::update_article &&
      !request.article_id) {
    add_issue(result, "/article_id",
              "is required for an update_article request");
  }
  if (request.article_id && !domain::is_valid_id(request.article_id->value, "art_")) {
    add_issue(result, "/article_id", "must be an art_ ULID");
  }

  std::unordered_set<std::string> page_ids;
  for (std::size_t index = 0; index < request.pages.size(); ++index) {
    const auto path = "/pages/" + std::to_string(index);
    append_issues(result, domain::validate(request.pages[index]), path);
    if (domain::needs_extraction_review(request.pages[index].text_status,
                                        request.pages[index].require_review)) {
      add_issue(result, path + "/text_status",
                "extracted evidence must be reviewed before model use");
    } else if (request.pages[index].text_status ==
               domain::TextStatus::failed) {
      add_issue(result, path + "/text_status",
                "failed extraction cannot be used as model evidence");
    } else if (request.pages[index].text_status == domain::TextStatus::blank) {
      add_issue(result, path + "/text_status",
                "a blank page cannot be used as model evidence");
    }
    if (!page_ids.insert(request.pages[index].page_id.value).second) {
      add_issue(result, path + "/page_id",
                "must be unique within model evidence");
    }
  }
  return result;
}

domain::ValidationResult ProposalValidator::validate_response(
    const domain::ArticleProposal& proposal,
    const ProposalGenerationRequest& request) const {
  auto result = domain::validate(proposal);

  if (proposal.operation != request.operation) {
    add_issue(result, "/operation", "must match the requested operation");
  }
  if (proposal.article.title != request.concept_title) {
    add_issue(result, "/article/title",
              "must exactly match the requested concept title");
  }
  if (proposal.article.slug != request.concept_slug.value_or(
          canonical_concept_slug(request.concept_title))) {
    add_issue(result, "/article/slug",
              "must equal the canonical slug for the requested concept");
  }

  // Presence/operation rules are owned by domain::validate. This comparison
  // adds only the request-specific identity binding needed at generation time.
  if (proposal.article.article_id != request.article_id) {
    add_issue(result, "/article/article_id", "must match the requested article ID");
  }

  PageIndex pages;
  for (const auto& page : request.pages) {
    pages.emplace(page.page_id.value, &page);
  }

  for (std::size_t section_index = 0;
       section_index < proposal.sections.size(); ++section_index) {
    const auto& section = proposal.sections[section_index];
    for (std::size_t block_index = 0;
         block_index < section.blocks.size(); ++block_index) {
      const auto& block = section.blocks[block_index];
      for (std::size_t citation_index = 0;
           citation_index < block.citations.size(); ++citation_index) {
        validate_citation(
            block.citations[citation_index],
            "/sections/" + std::to_string(section_index) + "/blocks/" +
                std::to_string(block_index) + "/citations/" +
                std::to_string(citation_index),
            pages, result);
      }
    }
  }

  for (std::size_t concept_index = 0;
       concept_index < proposal.related_concepts.size(); ++concept_index) {
    const auto& related = proposal.related_concepts[concept_index];
    for (std::size_t citation_index = 0;
         citation_index < related.citations.size(); ++citation_index) {
      validate_citation(
          related.citations[citation_index],
          "/related_concepts/" + std::to_string(concept_index) +
              "/citations/" + std::to_string(citation_index),
          pages, result);
    }
  }
  return result;
}

}  // namespace kc::models
