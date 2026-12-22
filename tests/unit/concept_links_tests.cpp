// Links between articles: lexical mention matching, deterministic related
// concept normalization, and wiki-link rendering.
#include "kc/domain/concept.hpp"
#include "kc/domain/id.hpp"
#include "kc/models/concept_links.hpp"
#include "kc/vault/rendering.hpp"

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::optional<std::string> matched(const std::string_view text, const std::string_view phrase) {
  const auto span = kc::domain::find_lexical_phrase(text, phrase);
  if (!span) return std::nullopt;
  return std::string(text.substr(span->begin, span->end - span->begin));
}

const kc::domain::PageId page_id{"pg_01ARZ3NDEKTSV4RRFFQ69G5FAV"};

kc::domain::Citation cite(const std::string& quote, const std::size_t start = 0) {
  return {.page_id = page_id, .start_char = start, .end_char = start + quote.size(), .quote = quote};
}

kc::domain::ArticleProposal proposal_with(std::vector<kc::domain::ProposalBlock> blocks,
                                          std::vector<kc::domain::RelatedConcept> related) {
  kc::domain::ArticleProposal proposal;
  proposal.article.title = "Bayes' Rule";
  proposal.article.slug = "bayes-rule";
  proposal.sections.push_back({.key = kc::domain::SectionKey::working_explanation,
                               .heading = "Working explanation",
                               .blocks = std::move(blocks)});
  proposal.related_concepts = std::move(related);
  return proposal;
}

kc::models::ProposalGenerationRequest request_with(std::vector<kc::models::KnownConcept> known) {
  return {.concept_title = "Bayes' Rule", .known_concepts = std::move(known)};
}

std::string render(const kc::domain::ArticleProposal& proposal) {
  kc::vault::CitationState citations;
  citations.pages.emplace(page_id.value, kc::vault::SourceReference{
      .page_id = page_id, .page_number = 2, .source_kind = kc::domain::SourceKind::pdf,
      .display_name = "Notes", .vault_source_path = "_sources/notes.pdf"});
  return kc::vault::render_article(proposal, kc::domain::generate_article_id(), {}, citations,
                                   std::nullopt).content;
}

}  // namespace

TEST_CASE("lexical phrase search ignores case and punctuation but not word boundaries") {
  CHECK(matched("Recall Bayes’ rule here.", "Bayes' Rule") == "Bayes’ rule");
  CHECK(matched("P(A|B) is a CONDITIONAL  probability.", "Conditional Probability") ==
        "CONDITIONAL  probability");
  CHECK(matched("Using C++ daily", "C++") == "C++");
  CHECK(matched("Café au lait", "CAFE\u0301") == "Café");
  CHECK_FALSE(matched("Probabilistic reasoning", "Probability"));
  CHECK_FALSE(matched("rule of Bayes", "Bayes' Rule"));
  CHECK_FALSE(matched("anything", "!!!"));
  CHECK_FALSE(matched("", "Bayes"));
}

TEST_CASE("related concepts resolve to known titles, merge, and drop self-links") {
  auto proposal = proposal_with(
      {{.text = "Bayes' rule reverses a conditioning.", .citations = {cite("reverse")}}},
      {{.title = "conditional probability", .reason = "", .citations = {cite("a", 0)}},
       {.title = "Conditional-Probability", .reason = "It is defined from it.", .citations = {cite("b", 1)}},
       {.title = "bayes rule", .reason = "Self.", .citations = {cite("c", 2)}},
       {.title = "Total Probability", .reason = "Alias.", .citations = {cite("d", 3)}},
       {.title = "Prosecutor's Fallacy", .reason = "No article yet.", .citations = {cite("e", 4)}}});
  kc::models::link_known_concepts(
      proposal, request_with({{.title = "Conditional Probability", .aliases = {}},
                              {.title = "Law of Total Probability", .aliases = {"Total Probability"}}}));

  REQUIRE(proposal.related_concepts.size() == 3U);
  CHECK(proposal.related_concepts[0].title == "Conditional Probability");
  CHECK(proposal.related_concepts[0].reason == "It is defined from it.");
  CHECK(proposal.related_concepts[0].citations.size() == 2U);
  CHECK(proposal.related_concepts[1].title == "Law of Total Probability");
  CHECK(proposal.related_concepts[2].title == "Prosecutor's Fallacy");
}

TEST_CASE("known concepts named in cited quotes become grounded related concepts") {
  const auto naming = cite("uses conditional probability", 5);
  auto proposal = proposal_with(
      {{.text = "The rule follows from the definition.", .citations = {naming, cite("other", 40)}}},
      {});
  kc::models::link_known_concepts(
      proposal, request_with({{.title = "Conditional Probability", .aliases = {}},
                              {.title = "Markov Chains", .aliases = {}},
                              {.title = "Independence", .aliases = {"other"}}}));
  REQUIRE(proposal.related_concepts.size() == 2U);
  CHECK(proposal.related_concepts[0].title == "Conditional Probability");
  CHECK(proposal.related_concepts[0].reason.empty());
  REQUIRE(proposal.related_concepts[0].citations.size() == 1U);
  CHECK(proposal.related_concepts[0].citations[0].start_char == naming.start_char);
  CHECK(proposal.related_concepts[1].title == "Independence");

  // An update keeps its approved relationships; mentions do not duplicate them.
  auto update = proposal_with({{.text = "Again.", .citations = {naming}}}, {});
  kc::models::link_known_concepts(
      update, request_with({{.title = "Conditional Probability", .aliases = {}}}),
      {{.title = "Conditional Probability", .reason = "Approved.", .citations = {naming}}});
  CHECK(update.related_concepts.empty());
}

TEST_CASE("articles never render an empty related concepts heading") {
  const auto without = render(proposal_with({{.text = "Plain text.", .citations = {cite("x")}}}, {}));
  CHECK(without.find("Related concepts") == std::string::npos);
  CHECK(without.find("## Sources") != std::string::npos);

  const auto with = render(proposal_with({{.text = "Plain text.", .citations = {cite("x")}}},
      {{.title = "Conditional Probability", .reason = "Defined from it.", .citations = {cite("x")}}}));
  CHECK(with.find("## Related concepts\n\n- [[Conditional Probability]] — Defined from it\\. [^" +
                  page_id.value + "]") != std::string::npos);
}

TEST_CASE("the first mention of each related concept in prose becomes a wiki link") {
  auto proposal = proposal_with(
      {{.text = "Bayes' rule uses conditional probability, then probability again.",
        .citations = {cite("x")}},
       {.text = "Conditional Probability (again) is not linked twice.", .citations = {cite("x")}}},
      {{.title = "Conditional Probability", .reason = "", .citations = {cite("x")}},
       {.title = "Probability", .reason = "", .citations = {cite("x")}},
       {.title = "Bayes' Rule", .reason = "Self.", .citations = {cite("x")}}});
  proposal.sections.front().heading = "Conditional probability heading";
  const auto content = render(proposal);

  // Text around links keeps its usual escaping and spacing. The longer title
  // wins its overlap, the article never links itself, and headings stay plain.
  CHECK(content.find("Bayes\\' rule uses [[Conditional Probability|conditional probability]]\\, "
                     "then [[Probability|probability]] again\\. [^") != std::string::npos);
  CHECK(content.find("Conditional Probability \\(again\\) is not linked twice\\.") !=
        std::string::npos);
  CHECK(content.find("## Conditional probability heading") != std::string::npos);
  CHECK(content.find("[[Bayes' Rule|") == std::string::npos);
}
