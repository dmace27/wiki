#include "kc/review/suggestion_check.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using kc::review::check_suggestion;

TEST_CASE("a number the model changed is flagged on its own line", "[suggestion-check]") {
  // The author wrote 1/2 on the last line and the model "fixed" it to 1/4. The
  // draft has a 4 elsewhere on the page, which must not hide the change.
  const std::string draft =
      "Toss 2 coma.\n"
      "1B (0) = P(x.0) - 4\n"
      "→ (TY)\n"
      "Pк (г) - P(x=2) =- → (#н)\n"
      "Pr ()=0 for all other value of x\n";
  const std::string suggestion =
      "Toss 2 coins.\n"
      "$p_X(0) = P(X=0) = \\frac{1}{4} \\to (TT)$\n"
      "\n"
      "$p_X(2) = P(X=2) = \\frac{1}{4} \\to (HH)$\n"
      "$p_X(x) = 0$ for all other values of $x$\n";
  const auto flags = check_suggestion(draft, suggestion);
  REQUIRE(flags.size() == 1U);
  CHECK(flags[0].line == 4U);
  CHECK(flags[0].unmatched == std::vector<std::string>{"4"});
  CHECK_FALSE(flags[0].draft_lines.empty());
}

TEST_CASE("usual OCR misreadings are not flagged", "[suggestion-check]") {
  // Lone lookalikes stand for digits, a missing 1 is ignored, and a stacked
  // fraction may be split across lines.
  CHECK(check_suggestion("P(X=T) = Ż\n", "$P(X=1) = \\frac{1}{2}$\n").empty());
  CHECK(check_suggestion("P(B) =\n26\n5Z\n", "$P(B) = \\frac{26}{52}$\n").empty());
  CHECK(check_suggestion("P(A) = \n13\nSz\n", "$P(A) = \\frac{13}{52}$\r\n").empty());
  // Letters inside a word are not lookalikes.
  CHECK(check_suggestion("the supports size\n", "the 5 supports size\n").size() == 1U);
}

TEST_CASE("only a different comparison sign is flagged", "[suggestion-check]") {
  const auto flags = check_suggestion("P(X < t) for x\n", "$P(X \\geq t)$ for x\n");
  REQUIRE(flags.size() == 1U);
  CHECK(flags[0].unmatched == std::vector<std::string>{"≥"});
  CHECK(check_suggestion("P(X < t) for x\n", "$P(X \\lt t)$ for x\n").empty());
  CHECK(check_suggestion("P(X t) for x\n", "$P(X \\geq t)$ for x\n").empty());
}

TEST_CASE("blank and unrelated text is handled", "[suggestion-check]") {
  CHECK(check_suggestion("", "").empty());
  CHECK(check_suggestion("draft 7\n", "").empty());
  CHECK(check_suggestion("", "no numbers\n").empty());
  const auto flags = check_suggestion("", "line\nx = 7\n");
  REQUIRE(flags.size() == 1U);
  CHECK(flags[0].line == 2U);
  CHECK(flags[0].draft_lines.empty());
}

TEST_CASE("a suggestion of only illegible markers has no readable text", "[suggestion-check]") {
  using kc::review::has_readable_text;
  CHECK_FALSE(has_readable_text(""));
  CHECK_FALSE(has_readable_text("[illegible]\n"));
  CHECK_FALSE(has_readable_text(" [illegible]\r\n\n\t[illegible][illegible]"));
  CHECK(has_readable_text("x = [illegible]\n"));
  CHECK(has_readable_text("[illegible"));
  const auto html = kc::review::render_suggestion_review(
      {{.page_number = 1, .image_file = "page-0001.png", .suggestion = "[illegible]\n"}});
  CHECK(html.find("cannot be accepted") != std::string::npos);
}

TEST_CASE("the review document escapes page text and marks flagged lines", "[suggestion-check]") {
  const auto html = kc::review::render_suggestion_review(
      {{.page_number = 3,
        .image_file = "page-0003.png",
        .suggestion = "<script>alert(1)</script>\na < 7\n",
        .flags = {{.line = 2, .unmatched = {"7"}, .draft_lines = {"a <b> T"}}}},
       {.page_number = 4, .image_file = "page-0004.png", .suggestion = "x\n", .draft_is_blank = true}});
  CHECK(html.find("<script") == std::string::npos);
  CHECK(html.find("<li>&lt;script&gt;alert(1)&lt;/script&gt;</li>") != std::string::npos);
  CHECK(html.find("<li class=\"flag\">a &lt; 7") != std::string::npos);
  CHECK(html.find("a &lt;b&gt; T") != std::string::npos);
  CHECK(html.find("src=\"page-0003.png\"") != std::string::npos);
  CHECK(html.find("OCR read nothing on this page") != std::string::npos);
}
