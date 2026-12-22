#include "kc/models/concept_links.hpp"

#include "kc/domain/concept.hpp"

#include <algorithm>
#include <array>
#include <utility>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace kc::models {
namespace {

/// Identity key, or the raw bytes for text that cannot be normalized. Proposal
/// text has already been validated, so the fallback only guards stray input.
std::string identity(const std::string_view text) {
  try {
    return domain::concept_identity_key(text);
  } catch (const std::invalid_argument&) {
    return std::string(text);
  }
}

/// Case- and punctuation-insensitive form; empty for text without words.
std::string lexical(const std::string_view text) {
  try {
    return domain::normalize_lexical_text(text);
  } catch (const std::invalid_argument&) {
    return {};
  }
}

bool mentions(const std::string_view text, const std::string_view name) {
  try {
    return domain::find_lexical_phrase(text, name).has_value();
  } catch (const std::invalid_argument&) {
    return false;
  }
}

/// Maps a normalized name to the one concept title it names. A name that two
/// different concepts share is ambiguous and resolves to nothing.
class NameIndex {
 public:
  void add(const std::string& key, const std::string& title) {
    if (key.empty()) {
      return;
    }
    const auto [found, inserted] = titles_.emplace(key, title);
    if (!inserted && found->second != title) {
      found->second.reset();
    }
  }

  [[nodiscard]] bool contains(const std::string& key) const {
    return !key.empty() && titles_.contains(key);
  }

  [[nodiscard]] std::optional<std::string> find(const std::string& key) const {
    const auto found = titles_.find(key);
    return found == titles_.end() ? std::nullopt : found->second;
  }

 private:
  std::unordered_map<std::string, std::optional<std::string>> titles_;
};

void add_citations(std::vector<domain::Citation>& target,
                   const std::vector<domain::Citation>& additions) {
  for (const auto& citation : additions) {
    const bool present = std::ranges::any_of(target, [&](const auto& existing) {
      return existing.page_id.value == citation.page_id.value &&
             existing.start_char == citation.start_char &&
             existing.end_char == citation.end_char;
    });
    if (!present) {
      target.push_back(citation);
    }
  }
}

}  // namespace

void link_known_concepts(domain::ArticleProposal& proposal,
                         const ProposalGenerationRequest& request,
                         const std::vector<domain::RelatedConcept>& retained) {
  const auto self_identity = identity(request.concept_title);
  const auto self_lexical = lexical(request.concept_title);
  const auto is_self = [&](const std::string& name) {
    const auto words = lexical(name);
    return identity(name) == self_identity ||
           (!words.empty() && words == self_lexical);
  };

  // Exact identity beats a punctuation-insensitive match, and a title beats
  // an alias, so "Bayes Rule" can still resolve when only "Bayes' Rule" exists.
  NameIndex title_identity;
  NameIndex alias_identity;
  NameIndex title_lexical;
  NameIndex alias_lexical;
  for (const auto& known : request.known_concepts) {
    title_identity.add(identity(known.title), known.title);
    title_lexical.add(lexical(known.title), known.title);
    for (const auto& alias : known.aliases) {
      alias_identity.add(identity(alias), known.title);
      alias_lexical.add(lexical(alias), known.title);
    }
  }
  // The known concept a name refers to, or nothing for an unknown name or an
  // alias that several concepts share. A shared alias never falls through to
  // a weaker match: it names no single article.
  const auto resolve_known = [&](const std::string& name) -> std::optional<std::string> {
    const auto key = identity(name);
    const auto words = lexical(name);
    const std::array<std::pair<const NameIndex*, const std::string*>, 4> order{
        {{&title_identity, &key}, {&alias_identity, &key},
         {&title_lexical, &words}, {&alias_lexical, &words}}};
    for (const auto& [index, lookup] : order) {
      if (index->contains(*lookup)) return index->find(*lookup);
    }
    return std::nullopt;
  };
  const auto resolve = [&](const std::string& name) {
    return resolve_known(name).value_or(name);
  };

  std::vector<domain::RelatedConcept> linked;
  std::unordered_map<std::string, std::size_t> position;
  for (auto& related : proposal.related_concepts) {
    if (is_self(related.title)) {
      continue;
    }
    related.title = resolve(related.title);
    const auto key = identity(related.title);
    if (const auto found = position.find(key); found != position.end()) {
      auto& existing = linked[found->second];
      if (existing.reason.empty()) {
        existing.reason = related.reason;
      }
      add_citations(existing.citations, related.citations);
      continue;
    }
    position.emplace(key, linked.size());
    linked.push_back(std::move(related));
  }

  std::unordered_set<std::string> already_related;
  for (const auto& related : retained) {
    already_related.insert(identity(related.title));
  }
  for (const auto& known : request.known_concepts) {
    const auto key = identity(known.title);
    if (position.contains(key) || already_related.contains(key) || is_self(known.title)) {
      continue;
    }
    // Only names that resolve to this concept count as mentions. An alias
    // shared with another concept, or equal to another concept's title, is
    // left out, so it can neither link both concepts nor the wrong one.
    std::vector<std::string> names{known.title};
    for (const auto& alias : known.aliases) {
      if (resolve_known(alias) == known.title) names.push_back(alias);
    }
    std::vector<domain::Citation> citations;
    for (const auto& section : proposal.sections) {
      for (const auto& block : section.blocks) {
        for (const auto& citation : block.citations) {
          const bool named = std::ranges::any_of(names, [&](const auto& name) {
            return mentions(citation.quote, name);
          });
          if (named) {
            add_citations(citations, {citation});
          }
        }
      }
    }
    if (!citations.empty()) {
      position.emplace(key, linked.size());
      linked.push_back({.title = known.title, .reason = {}, .citations = std::move(citations)});
    }
  }
  proposal.related_concepts = std::move(linked);
}

}  // namespace kc::models
