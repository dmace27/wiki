#include "kc/domain/markdown.hpp"
#include "kc/domain/types.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <stdexcept>
#include <string>

using kc::domain::markdown_inline;
using kc::domain::markdown_literal;
using kc::domain::searchable_text;

TEST_CASE("ordinary prose punctuation is not escaped") {
  const std::string prose =
      "Mathematically, P(A|B) = P(A ∩ B) / P(B), so it's \"conditional\"; "
      "is that right? Yes: 50% of 1/2 - see e.g. snake_case, C# and x^2 + y!";
  CHECK(markdown_inline(prose) == prose);
  CHECK(markdown_literal(prose) == prose);
  CHECK(markdown_inline("a < b, b > c, A & B, 3 * 4 = 12") == "a < b, b > c, A & B, 3 \\* 4 = 12");
}

TEST_CASE("characters that would start Markdown or Obsidian syntax are escaped") {
  const auto [input, expected] = GENERATE(table<std::string, std::string>({
      {"# Heading", "\\# Heading"},
      {"#tag here", "\\#tag here"},
      {"Closing #", "Closing \\#"},
      {"- item", "\\- item"},
      {"+ item", "\\+ item"},
      {"> quote", "\\> quote"},
      {"1. item", "1\\. item"},
      {"12) item", "12\\) item"},
      {"1.5 is a number", "1.5 is a number"},
      {"[link](https://evil.test/x)", "\\[link\\](https\\:\\/\\/evil\\.test\\/x)"},
      {"visit www.evil.test now", "visit www\\.evil\\.test now"},
      {"[[Wiki]] ![[Embed]]", "\\[\\[Wiki\\]\\] !\\[\\[Embed\\]\\]"},
      {"[^fake]: injected", "\\[^fake\\]: injected"},
      {"<img src=x> </b> <!-- c --> <?php", "\\<img src=x> \\</b> \\<!-- c --> \\<?php"},
      {"&amp; &#60;", "\\&amp; \\&\\#60;"},
      {"`code` ~~strike~~", "\\`code\\` \\~\\~strike\\~\\~"},
      {"==highlight== %%comment%%", "\\=\\=highlight\\=\\= \\%\\%comment\\%\\%"},
      {"_emphasis_ and __strong__", "\\_emphasis\\_ and \\_\\_strong\\_\\_"},
      {"end ^block-id", "end \\^block-id"},
      {"mail me@example.com", "mail me\\@example.com"},
      {"back\\slash", "back\\\\slash"},
      {"line\n\n# not a heading\n- not a list", "line \\# not a heading - not a list"},
  }));
  CAPTURE(input);
  CHECK(markdown_inline(input) == expected);
  CHECK(markdown_literal(input) == expected);
}

TEST_CASE("validated inline math is written unescaped") {
  CHECK(markdown_inline("So $P(A \\mid B) = \\frac{P(A \\cap B)}{P(B)}$, as noted.") ==
        "So $P(A \\mid B) = \\frac{P(A \\cap B)}{P(B)}$, as noted.");
  CHECK(markdown_inline("$\\frac{25}{204}$ and $x_1^{2}$") == "$\\frac{25}{204}$ and $x_1^{2}$");
  CHECK(markdown_inline("$\\{1, 2\\} \\subseteq [0, 1] \\\\ 50\\%$") ==
        "$\\{1, 2\\} \\subseteq [0, 1] \\\\ 50\\%$");
  // Titles and source labels never contain math.
  CHECK(markdown_literal("$x$") == "\\$x\\$");
}

TEST_CASE("dollar signs that do not pair stay literal") {
  const auto [input, expected] = GENERATE(table<std::string, std::string>({
      {"costs $5 and $10", "costs \\$5 and \\$10"},
      {"a literal \\$5", "a literal \\$5"},
      {"$ x$", "\\$ x\\$"},
      {"$x $", "\\$x \\$"},
      {"$x$5", "\\$x\\$5"},
      {"$$x$$", "\\$\\$x\\$\\$"},
      {"$a \\$ b$", "\\$a \\$ b\\$"},
      {"unclosed $x", "unclosed \\$x"},
  }));
  CAPTURE(input);
  CHECK(markdown_inline(input) == expected);
}

TEST_CASE("math that could emit links HTML or macros is rejected") {
  const std::string math = GENERATE(
      std::string("$\\href{https://evil.test}{x}$"), std::string("$\\url{x}$"),
      std::string("$\\htmlClass{a}{x}$"), std::string("$\\style{color:red}{x}$"),
      std::string("$\\newcommand{\\x}{y}$"), std::string("$\\def\\x{y}$"),
      std::string("$\\require{action}$"), std::string("$[[Page]]$"),
      std::string("$<img src=x>$"), std::string("$x`y$"), std::string("$&amp;$"),
      std::string("$50%$"), std::string("$https://evil.test$"));
  CAPTURE(math);
  CHECK_THROWS_AS(markdown_inline(math), std::invalid_argument);
  CHECK_NOTHROW(markdown_literal(math));

  kc::domain::ArticleProposal proposal;
  proposal.article.title = "Topic";
  proposal.sections.push_back({.key = kc::domain::SectionKey::working_explanation,
                               .heading = "Definition",
                               .blocks = {{.kind = kc::domain::BlockKind::paragraph,
                                           .text = "Text " + math}}});
  CHECK_FALSE(kc::domain::validate_markdown(proposal));
  proposal.sections.front().blocks.front().text = "Text $P(A)$ and $5";
  CHECK(kc::domain::validate_markdown(proposal));
}

TEST_CASE("model emphasis and script tags render instead of showing literally") {
  CHECK(markdown_inline("the *k*-th trial and **all** of them") ==
        "the *k*-th trial and **all** of them");
  CHECK(markdown_inline("*k* trials") == "*k* trials");
  CHECK(markdown_inline("2*3*4 and ***x*** and * a *") ==
        "2\\*3\\*4 and \\*\\*\\*x\\*\\*\\* and \\* a \\*");
  CHECK(markdown_inline("*[link](x)*") == "*\\[link\\](x)*");
  CHECK(markdown_inline("x<sup>k</sup> and A<sub>1</sub>, p<SUP>n-1</SUP>") ==
        "x$^{k}$ and A$_{1}$, p$^{n-1}$");
  CHECK(markdown_inline("<sup onclick=x>k</sup>") == "\\<sup onclick=x>k\\</sup>");
  CHECK(markdown_inline("<sup>[[x]]</sup>") == "\\<sup>\\[\\[x\\]\\]\\</sup>");
  CHECK(markdown_literal("*k* x<sup>2</sup>") == "\\*k\\* x\\<sup>2\\</sup>");
}

TEST_CASE("search text keeps only the readable article body") {
  const std::string article =
      "---\n"
      "kc_schema: 1\n"
      "article_id: \"art_01J00000000000000000000000\"\n"
      "title: \"Conditional Probability\"\n"
      "aliases: []\n"
      "---\n\n"
      "# Conditional Probability\n\n"
      "<!-- kc:managed:start id=\"knowledge-compiler\" -->\n\n"
      "## Definition\n\n"
      "So $P(A \\mid B)$ \\[not a link\\], *k*-th, it's 1\\. fine. [^pg_01J00000000000000000000000]\n\n"
      "- [[Bayes' Law]] — related\n\n"
      "## Sources\n\n"
      "[^pg_01J00000000000000000000000]: [Notes.pdf, p. 1](_sources/notes.pdf#page=1)\n\n"
      "<!-- kc:managed:end -->\n"
      "User note with a [link](https://example.test).\n";
  CHECK(searchable_text(article) ==
        "Conditional Probability Definition So $P(A \\mid B)$ [not a link], k-th, it's 1. fine. "
        "Bayes' Law — related Sources User note with a link.");
}

TEST_CASE("search text keeps the words of escaped literal brackets") {
  CHECK(searchable_text(markdown_inline("[^fake]: x, [a](b) and [[W]] [^n] end")) ==
        "[^fake]: x, [a](b) and [[W]] [^n] end");
  CHECK(searchable_text("Text [^pg_1] more [^pg_2]") == "Text more");
}
