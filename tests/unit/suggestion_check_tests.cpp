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

TEST_CASE("symbols the model swapped are flagged", "[suggestion-check]") {
  // Goodnotes page 16: the author wrote P(A_1|A_2), the model P(A_2|A_1), and
  // OCR lost the 1 and misread the 2.
  const std::string draft = "P(A.. An) = P(A) P(A(Ad) P(Aa(A., A) .. P(An (A, Ae, +, An.)\n";
  const auto swapped = check_suggestion(
      draft, "$P(A_1 \\dots A_n) = P(A_1) P(A_2|A_1) P(A_3|A_1, A_2) \\dots P(A_n|A_1, A_2, \\dots, A_{n-1})$\n");
  REQUIRE(swapped.size() == 1U);
  CHECK(swapped[0].swapped == std::vector<std::string>{"A_2|A_1"});
  const auto written = check_suggestion(
      draft, "$P(A_1 \\dots A_n) = P(A_1) P(A_1|A_2) P(A_3|A_1, A_2) \\dots P(A_n|A_1, A_2, \\dots, A_{n-1})$\n");
  CHECK((written.empty() || written[0].swapped.empty()));
  CHECK(check_suggestion("P(B|A)\n", "$P(A|B)$\n")[0].swapped == std::vector<std::string>{"A|B"});
}

TEST_CASE("orders that are written both ways or do not matter are not flagged", "[suggestion-check]") {
  // OCR reads a stacked fraction's lines in another order than LaTeX writes them.
  CHECK(check_suggestion("P(B/4) P(A)\nP(A|B) =\nP(B)\n", "$P(A|B) = \\frac{P(B|A) P(A)}{P(B)}$\n").empty());
  // A comma, an intersection, or a sum means the same in either order.
  CHECK(check_suggestion("P(B, A) = P(BnA)\n", "$P(A, B) = P(A \\cap B)$\n").empty());
  CHECK(check_suggestion("Y = X + Z\n", "$Y = Z + X$\n").empty());
}

TEST_CASE("words OCR read nothing like are flagged", "[suggestion-check]") {
  CHECK(check_suggestion("Toss two coma, then count heade\n", "Toss two coins, then count heads\n").empty());
  // Vision reads some Latin handwriting as Cyrillic letters that look the same.
  CHECK(check_suggestion("Heart\nМ:сk\n", "Heart\nNick\n").empty());
  const auto flags = check_suggestion("Toss two coma, then count heade\n", "Roll two dice, then count heads\n");
  REQUIRE(flags.size() == 1U);
  CHECK(flags[0].words == std::vector<std::string>{"Roll", "dice"});
  CHECK(flags[0].unmatched.empty());
  // Words inside math are symbols, and short words are too easy to match.
  CHECK(check_suggestion("P(X = k)\nand nt\n", "$P(\\text{win} = k)$\nand not\n").empty());
}

TEST_CASE("a line the model left out is flagged after the line before it", "[suggestion-check]") {
  const std::string draft =
      "Toss 2 coins and count the heads.\n"
      "Every outcome happens with equal chance\n"
      "The support is 0, 1, and 2.\n";
  const auto flags = check_suggestion(draft, "Toss 2 coins and count the heads.\nThe support is 0, 1, and 2.\n");
  REQUIRE(flags.size() == 1U);
  CHECK(flags[0].line == 1U);
  CHECK(flags[0].missing == std::vector<std::string>{"Every outcome happens with equal chance"});
  // OCR garbles words, and a garbled line the model kept is not missing.
  CHECK(check_suggestion("Toss 2 coins.\nEach tosa is indepndent of tho otbers\n",
                         "Toss 2 coins.\nEach toss is independent of the others\n")
            .empty());
  // Garbled math has too few words to tell.
  CHECK(check_suggestion("x = 2\n(ex) pe-к (9)\n", "$x = 2$\n").empty());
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
        .suggestion = "<script>alert(1)</script>\na < 7\nP(A|B) alert\n",
        .flags = {{.line = 2, .unmatched = {"7"}, .draft_lines = {"a <b> T"}},
                  {.line = 3, .swapped = {"A|B"}, .words = {"alert"}, .missing = {"left <out>"}}}},
       {.page_number = 4, .image_file = "page-0004.png", .suggestion = "x\n", .draft_is_blank = true}});
  CHECK(html.find("<script") == std::string::npos);
  CHECK(html.find("<li>&lt;script&gt;alert(1)&lt;/script&gt;</li>") != std::string::npos);
  CHECK(html.find("<li class=\"flag\">a &lt; 7") != std::string::npos);
  CHECK(html.find("a &lt;b&gt; T") != std::string::npos);
  CHECK(html.find("Not in OCR: 7") != std::string::npos);
  CHECK(html.find("src=\"page-0003.png\"") != std::string::npos);
  CHECK(html.find("OCR has the other order: A|B") != std::string::npos);
  CHECK(html.find("OCR read nothing like: alert") != std::string::npos);
  CHECK(html.find("Missing after this line? OCR read: left &lt;out&gt;") != std::string::npos);
  CHECK(html.find("OCR read nothing on this page") != std::string::npos);
}
