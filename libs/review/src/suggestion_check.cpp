#include "kc/review/suggestion_check.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <utility>

namespace kc::review {
namespace {

/// Characters of one line, each a whole UTF-8 sequence.
using Characters = std::vector<std::string>;
/// How often each character and each pair of neighbors occurs in a line.
using Features = std::map<std::string, int>;

/// Lines less alike than this are treated as unrelated.
constexpr double minimum_similarity = 0.25;

constexpr std::array<std::string_view, 5> comparison_signs{"<", ">", "≤", "≥", "≠"};

/// Shapes Vision reports in place of a handwritten digit, seen on real notes.
/// They count only outside words: "Sz" can be 52, but the "s" in "supports" is no 5.
/// The 4 has no common lookalike, and the 1 is never checked.
constexpr std::array<std::pair<std::string_view, std::string_view>, 26> lookalikes{{
    {"0", "o"}, {"0", "O"}, {"0", "О"}, {"0", "о"}, {"0", "°"}, {"0", "Q"},
    {"2", "z"}, {"2", "Z"}, {"2", "Ż"}, {"2", "ż"}, {"2", "г"}, {"2", "?"},
    {"3", "З"}, {"3", "з"}, {"5", "s"}, {"5", "S"}, {"5", "Ѕ"}, {"6", "b"},
    {"6", "б"}, {"7", "T"}, {"7", "?"}, {"8", "B"}, {"8", "&"}, {"9", "g"},
    {"9", "q"}, {"9", "a"},
}};

bool is_digit(const std::string& character) {
  return character.size() == 1U && character[0] >= '0' && character[0] <= '9';
}

bool is_ascii_letter(const char value) {
  return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z');
}

/// Treat every non-ASCII character as a letter; it only has to keep Cyrillic
/// lookalikes inside a misread word from counting as digits.
bool is_letter(const std::string& character) {
  return character.size() > 1U || is_ascii_letter(character[0]);
}

std::vector<std::string> split_lines(const std::string_view text) {
  std::vector<std::string> lines;
  std::istringstream input{std::string(text)};
  for (std::string line; std::getline(input, line);) {
    if (line.ends_with('\r')) line.pop_back();
    lines.push_back(std::move(line));
  }
  return lines;
}

/// Reduce LaTeX to the characters OCR could have seen: comparison commands
/// become their sign, layout commands disappear, and other names stay.
Characters visible_characters(const std::string_view line) {
  static const std::map<std::string_view, std::string_view> commands{
      {"le", "≤"},  {"leq", "≤"},  {"ge", "≥"},   {"geq", "≥"},   {"ne", "≠"},
      {"neq", "≠"}, {"lt", "<"},   {"gt", ">"},   {"frac", ""},   {"dfrac", ""},
      {"tfrac", ""}, {"text", ""}, {"binom", ""}, {"cdot", ""},   {"dots", ""},
      {"ldots", ""}, {"cdots", ""}, {"left", ""}, {"right", ""},  {"to", ""},
      {"rightarrow", ""}, {"quad", ""}, {"qquad", ""}};
  constexpr std::string_view markup = "${}_^";
  Characters result;
  for (std::size_t at = 0; at < line.size();) {
    if (line[at] == '\\') {
      auto end = at + 1U;
      while (end < line.size() && is_ascii_letter(line[end])) ++end;
      const auto name = line.substr(at + 1U, end - at - 1U);
      if (const auto command = commands.find(name); command == commands.end()) {
        for (const char letter : name) result.emplace_back(1U, letter);
      } else if (!command->second.empty()) {
        result.emplace_back(command->second);
      }
      at = end;
      continue;
    }
    auto end = at + 1U;
    while (end < line.size() && (static_cast<unsigned char>(line[end]) & 0xC0U) == 0x80U) ++end;
    if (markup.find(line[at]) == std::string_view::npos) result.emplace_back(line.substr(at, end - at));
    at = end;
  }
  return result;
}

Features features_of(const Characters& characters) {
  Features features;
  std::string previous;
  for (auto character : characters) {
    if (character == " " || character == "\t") continue;
    if (character[0] >= 'A' && character[0] <= 'Z') {
      character[0] = static_cast<char>(character[0] - 'A' + 'a');
    }
    ++features[character];
    if (!previous.empty()) ++features[previous + character];
    previous = std::move(character);
  }
  return features;
}

/// Shared features as a fraction of all features (Dice coefficient), 0 to 1.
double similarity(const Features& left, const Features& right) {
  int total = 0;
  int shared = 0;
  for (const auto& [feature, count] : left) {
    total += count;
    if (const auto match = right.find(feature); match != right.end()) {
      shared += std::min(count, match->second);
    }
  }
  for (const auto& [feature, count] : right) total += count;
  return total == 0 ? 0.0 : 2.0 * shared / total;
}

/// Find the suggestion line each draft line belongs to, keeping both in reading
/// order and maximizing total similarity. Several draft lines may share one
/// suggestion line, because OCR splits stacked fractions. Unlike lines stay unset.
std::vector<std::optional<std::size_t>> align(const std::vector<Features>& draft,
                                              const std::vector<Features>& suggestion) {
  enum class Step { skip_draft_line, next_suggestion_line, match };
  const auto rows = draft.size();
  const auto columns = suggestion.size();
  // best[i][j] is the highest total for draft lines from i and suggestion lines from j.
  std::vector best(rows + 1U, std::vector<double>(columns + 1U, 0.0));
  std::vector steps(rows, std::vector(columns + 1U, Step::skip_draft_line));
  for (auto i = rows; i-- > 0U;) {
    for (auto j = columns + 1U; j-- > 0U;) {
      best[i][j] = best[i + 1U][j];
      if (j == columns) continue;
      if (best[i][j + 1U] > best[i][j]) {
        best[i][j] = best[i][j + 1U];
        steps[i][j] = Step::next_suggestion_line;
      }
      const auto score = similarity(draft[i], suggestion[j]);
      if (score >= minimum_similarity && score + best[i + 1U][j] >= best[i][j]) {
        best[i][j] = score + best[i + 1U][j];
        steps[i][j] = Step::match;
      }
    }
  }
  std::vector<std::optional<std::size_t>> matches(rows);
  for (std::size_t i = 0, j = 0; i < rows;) {
    switch (steps[i][j]) {
      case Step::next_suggestion_line: ++j; break;
      case Step::match: matches[i] = j; ++i; break;
      case Step::skip_draft_line: ++i; break;
    }
  }
  return matches;
}

/// List the draft lines that may show the same writing as each suggestion line.
/// An unmatched draft line, often half of a stacked fraction, counts for every
/// suggestion line between its matched neighbors, so it cannot cause a flag.
std::vector<std::vector<std::size_t>> find_evidence(const std::vector<Features>& draft,
                                                    const std::vector<Features>& suggestion) {
  std::vector<std::vector<std::size_t>> evidence(suggestion.size());
  if (suggestion.empty()) return evidence;
  const auto matches = align(draft, suggestion);
  std::size_t previous = 0;
  for (std::size_t i = 0; i < matches.size(); ++i) {
    auto last = suggestion.size() - 1U;
    for (auto next = i; next < matches.size(); ++next) {
      if (matches[next]) {
        last = *matches[next];
        break;
      }
    }
    const auto first = matches[i] ? *matches[i] : previous;
    for (auto line = first; line <= last; ++line) evidence[line].push_back(i);
    if (matches[i]) previous = *matches[i];
  }
  return evidence;
}

bool is_comparison(const std::string& character) {
  return std::ranges::find(comparison_signs, character) != comparison_signs.end();
}

bool is_lookalike(const std::string& character) {
  return std::ranges::any_of(lookalikes, [&](const auto& pair) { return pair.second == character; });
}

/// Count a digit in a draft line, including the characters OCR confuses with it
/// in a run of letters that are all lookalikes, such as "Sz" for 52.
int count_digit(const Characters& line, const std::string& digit) {
  const auto matches = [&](const std::string& character) {
    return character == digit ||
           std::ranges::find(lookalikes, std::pair<std::string_view, std::string_view>{
                                             digit, character}) != lookalikes.end();
  };
  std::ptrdiff_t count = 0;
  for (auto at = line.begin(); at != line.end();) {
    auto end = std::next(at);
    if (is_letter(*at)) {
      end = std::find_if_not(at, line.end(), is_letter);
      if (!std::all_of(at, end, is_lookalike)) {
        at = end;
        continue;
      }
    }
    count += std::count_if(at, end, matches);
    at = end;
  }
  return static_cast<int>(count);
}

/// List the digits and signs in `line` that its draft lines do not account for.
std::vector<std::string> unmatched_characters(const Characters& line,
                                              const std::vector<const Characters*>& evidence) {
  std::map<std::string, int> digits;
  std::vector<std::string> signs;
  for (const auto& character : line) {
    // OCR drops the 1 from most fractions and subscripts, so its absence from
    // the draft says nothing.
    if (is_digit(character) && character != "1") ++digits[character];
    if (is_comparison(character) && std::ranges::find(signs, character) == signs.end()) {
      signs.push_back(character);
    }
  }
  std::vector<std::string> unmatched;
  for (const auto& [digit, needed] : digits) {
    int found = 0;
    for (const auto* draft_line : evidence) found += count_digit(*draft_line, digit);
    if (found < needed) unmatched.push_back(digit);
  }
  // OCR often loses a sign completely. Only a different one is a disagreement.
  const auto draft_has = [&](const auto& matches) {
    return std::ranges::any_of(evidence, [&](const auto* draft_line) {
      return std::ranges::any_of(*draft_line, matches);
    });
  };
  if (draft_has(is_comparison)) {
    for (const auto& sign : signs) {
      if (!draft_has([&](const auto& character) { return character == sign; })) {
        unmatched.push_back(sign);
      }
    }
  }
  return unmatched;
}

std::string escape_html(const std::string_view text) {
  std::string escaped;
  for (const char character : text) {
    switch (character) {
      case '&': escaped += "&amp;"; break;
      case '<': escaped += "&lt;"; break;
      case '>': escaped += "&gt;"; break;
      case '"': escaped += "&quot;"; break;
      default: escaped += character;
    }
  }
  return escaped;
}

constexpr std::string_view document_start = R"(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Suggestion review</title>
<style>
:root { color-scheme: light dark; --flag: #fff0b8; --edge: #c98a00; --muted: #666; }
@media (prefers-color-scheme: dark) { :root { --flag: #4a3a08; --edge: #e0a526; --muted: #aaa; } }
body { font: 15px/1.5 system-ui, sans-serif; margin: 1.5rem; }
section { display: grid; grid-template-columns: 1fr 1fr; gap: 1.5rem; margin-top: 2rem; }
section h2, section > p { grid-column: 1 / -1; margin: 0; }
section img { width: 100%; position: sticky; top: 1rem; }
ol { margin: 0; padding-left: 3rem; font: 14px/1.6 ui-monospace, monospace; }
li { overflow-wrap: anywhere; white-space: pre-wrap; padding-left: .5rem; }
li::marker { color: var(--muted); }
li.flag { background: var(--flag); border-left: 4px solid var(--edge); }
.why { display: block; font-size: 12px; color: var(--muted); }
@media (max-width: 800px) { section { grid-template-columns: 1fr; } section img { position: static; } }
</style>
</head>
<body>
<h1>Suggestion review</h1>
<p>Highlighted lines have a number or comparison sign that OCR did not read on the page.
Check those first. <strong>Other lines can be wrong too:</strong> changed words, letters, and
symbols, a wrong 1, and missing lines are not detected.</p>
)";

}  // namespace

std::vector<SuggestionFlag> check_suggestion(const std::string_view draft,
                                             const std::string_view suggestion) {
  const auto prepare = [](const std::vector<std::string>& lines) {
    std::pair<std::vector<Characters>, std::vector<Features>> prepared;
    for (const auto& line : lines) {
      prepared.first.push_back(visible_characters(line));
      prepared.second.push_back(features_of(prepared.first.back()));
    }
    return prepared;
  };
  auto draft_lines = split_lines(draft);
  std::erase_if(draft_lines, [](const auto& line) {
    return line.find_first_not_of(" \t") == std::string::npos;
  });
  const auto [draft_characters, draft_features] = prepare(draft_lines);
  const auto [characters, features] = prepare(split_lines(suggestion));
  const auto evidence = find_evidence(draft_features, features);

  std::vector<SuggestionFlag> flags;
  for (std::size_t line = 0; line < characters.size(); ++line) {
    std::vector<const Characters*> read_there;
    for (const auto index : evidence[line]) read_there.push_back(&draft_characters[index]);
    auto unmatched = unmatched_characters(characters[line], read_there);
    if (unmatched.empty()) continue;
    SuggestionFlag flag{.line = line + 1U, .unmatched = std::move(unmatched)};
    for (const auto index : evidence[line]) flag.draft_lines.push_back(draft_lines[index]);
    flags.push_back(std::move(flag));
  }
  return flags;
}

bool has_readable_text(const std::string_view suggestion) {
  constexpr std::string_view marker = "[illegible]";  // Requested by the transcription prompt.
  for (std::size_t at = 0; at < suggestion.size();) {
    if (suggestion.substr(at).starts_with(marker)) {
      at += marker.size();
    } else if (std::string_view(" \t\r\n").find(suggestion[at]) != std::string_view::npos) {
      ++at;
    } else {
      return true;
    }
  }
  return false;
}

std::string render_suggestion_review(const std::vector<SuggestionReviewPage>& pages) {
  std::ostringstream html;
  html << document_start;
  for (const auto& page : pages) {
    html << "<section>\n<h2>Page " << page.page_number << "</h2>\n<p>";
    if (!has_readable_text(page.suggestion)) {
      html << "The model could not read this page, so its suggestion cannot be accepted. "
              "If the page has writing, type it into the draft file.";
    } else if (page.draft_is_blank) {
      html << "OCR read nothing on this page, so there is nothing to compare with. Check every line.";
    } else {
      html << page.flags.size() << " line(s) to check first.";
    }
    html << "</p>\n<img src=\"" << escape_html(page.image_file) << "\" alt=\"Page "
         << page.page_number << "\">\n<ol>\n";
    const auto lines = split_lines(page.suggestion);
    for (std::size_t index = 0; index < lines.size(); ++index) {
      const auto flag = std::ranges::find(page.flags, index + 1U, &SuggestionFlag::line);
      if (flag == page.flags.end()) {
        html << "<li>" << escape_html(lines[index]) << "</li>\n";
        continue;
      }
      html << "<li class=\"flag\">" << escape_html(lines[index]) << "<span class=\"why\">Not in OCR:";
      for (const auto& character : flag->unmatched) html << ' ' << escape_html(character);
      html << ". OCR read: ";
      if (flag->draft_lines.empty()) html << "nothing here";
      for (std::size_t i = 0; i < flag->draft_lines.size(); ++i) {
        html << (i == 0U ? "" : " / ") << escape_html(flag->draft_lines[i]);
      }
      html << "</span></li>\n";
    }
    html << "</ol>\n</section>\n";
  }
  html << "</body>\n</html>\n";
  return html.str();
}

}  // namespace kc::review
