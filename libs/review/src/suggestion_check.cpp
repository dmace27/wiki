#include "kc/review/suggestion_check.hpp"

#include <algorithm>
#include <array>
#include <cmath>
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
/// become their sign, layout commands disappear, and other names stay. If
/// `offsets` is given, it receives the byte where each character comes from.
Characters visible_characters(const std::string_view line,
                              std::vector<std::size_t>* const offsets = nullptr) {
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
      const auto before = result.size();
      if (const auto command = commands.find(name); command == commands.end()) {
        for (const char letter : name) result.emplace_back(1U, letter);
      } else if (!command->second.empty()) {
        result.emplace_back(command->second);
      }
      if (offsets != nullptr) offsets->resize(offsets->size() + result.size() - before, at);
      at = end;
      continue;
    }
    auto end = at + 1U;
    while (end < line.size() && (static_cast<unsigned char>(line[end]) & 0xC0U) == 0x80U) ++end;
    if (markup.find(line[at]) == std::string_view::npos) {
      result.emplace_back(line.substr(at, end - at));
      if (offsets != nullptr) offsets->push_back(at);
    }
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

// --- Reading the same writing: a weighted edit distance -------------------
//
// OCR garbles handwriting in predictable ways, so the cost of a difference
// depends on the characters: a lookalike or a lost 1 costs little, and so does
// punctuation, while an unrelated letter or digit costs a whole step.

/// Cyrillic letters Vision reports for Latin handwriting, which look the same.
constexpr std::array<std::pair<std::string_view, char>, 24> homoglyphs{{
    {"а", 'a'}, {"в", 'b'}, {"е", 'e'}, {"к", 'k'}, {"м", 'm'}, {"н", 'h'},
    {"о", 'o'}, {"р", 'p'}, {"с", 'c'}, {"т", 't'}, {"у", 'y'}, {"х", 'x'},
    {"А", 'a'}, {"В", 'b'}, {"Е", 'e'}, {"К", 'k'}, {"М", 'm'}, {"Н", 'h'},
    {"О", 'o'}, {"Р", 'p'}, {"С", 'c'}, {"Т", 't'}, {"У", 'y'}, {"Х", 'x'},
}};

/// The lower-case ASCII letter a character shows, or 0 if it shows none.
char letter_shown(const std::string& character) {
  if (character.size() == 1U && is_ascii_letter(character[0])) {
    return character[0] >= 'A' && character[0] <= 'Z' ? static_cast<char>(character[0] - 'A' + 'a')
                                                      : character[0];
  }
  const auto glyph = std::ranges::find(homoglyphs, character, [](const auto& pair) {
    return std::string_view(pair.first);
  });
  return glyph == homoglyphs.end() ? '\0' : glyph->second;
}

bool same_letter(const std::string& left, const std::string& right) {
  const auto letter = letter_shown(left);
  return letter != '\0' && letter == letter_shown(right);
}

bool is_punctuation(const std::string& character) {
  return character.size() == 1U && !is_ascii_letter(character[0]) && !is_digit(character);
}

/// Marks OCR reads interchangeably for a thin vertical stroke: a handwritten 1,
/// a conditional bar, a slash, or a parenthesis.
bool is_stroke(const std::string& character) {
  return character.size() == 1U && std::string_view("1|lI/()i,.").find(character[0]) != std::string_view::npos;
}

double substitution_cost(const std::string& written, const std::string& read) {
  if (written == read || same_letter(written, read)) return 0.0;
  if (std::ranges::find(lookalikes, std::pair<std::string_view, std::string_view>{written, read}) !=
      lookalikes.end()) {
    return 0.25;
  }
  if (is_stroke(written) && is_stroke(read)) return 0.25;
  return 1.0;
}

/// A character of the suggestion that OCR did not read at all.
double omission_cost(const std::string& written) {
  if (written == "1") return 0.25;  // OCR drops most 1s in fractions and subscripts.
  return is_punctuation(written) ? 0.5 : 1.0;
}

/// A character OCR read that the suggestion does not have.
double addition_cost(const std::string& read) { return is_punctuation(read) ? 0.5 : 1.0; }

/// A line's characters without spaces, which say nothing about handwriting,
/// and the byte each one comes from.
struct Comparable {
  Characters characters;
  std::vector<std::size_t> offsets;
};

Comparable comparable(const std::string_view line) {
  std::vector<std::size_t> offsets;
  const auto characters = visible_characters(line, &offsets);
  Comparable result;
  for (std::size_t index = 0; index < characters.size(); ++index) {
    if (characters[index] == " " || characters[index] == "\t") continue;
    result.characters.push_back(characters[index]);
    result.offsets.push_back(offsets[index]);
  }
  return result;
}

std::string joined(const Characters& characters) {
  std::string text;
  for (const auto& character : characters) text += character;
  return text;
}

/// Lowest cost of finding `written` somewhere in `read`. Every character of
/// `written` is accounted for, but `read` may have other text around it.
double reading_cost(const Characters& written, const Characters& read) {
  std::vector<double> previous(read.size() + 1U, 0.0);
  std::vector<double> current(read.size() + 1U);
  for (const auto& character : written) {
    current[0] = previous[0] + omission_cost(character);
    for (std::size_t j = 1; j <= read.size(); ++j) {
      current[j] = std::min({previous[j - 1U] + substitution_cost(character, read[j - 1U]),
                             previous[j] + omission_cost(character),
                             current[j - 1U] + addition_cost(read[j - 1U])});
    }
    std::swap(previous, current);
  }
  return *std::ranges::min_element(previous);
}

/// A suggestion line placed on what OCR read there, so that a part of the line
/// can be compared with the part of the OCR text it corresponds to.
class Reading {
 public:
  Reading(Comparable written, Characters read) : written_(std::move(written)), read_(std::move(read)) {
    const auto rows = written_.characters.size();
    const auto columns = read_.size();
    // cost[i][j]: cheapest reading of the first i written characters that ends
    // at read character j, as in reading_cost.
    std::vector cost(rows + 1U, std::vector<double>(columns + 1U, 0.0));
    for (std::size_t i = 1; i <= rows; ++i) {
      const auto& character = written_.characters[i - 1U];
      cost[i][0] = cost[i - 1U][0] + omission_cost(character);
      for (std::size_t j = 1; j <= columns; ++j) {
        cost[i][j] = std::min({cost[i - 1U][j - 1U] + substitution_cost(character, read_[j - 1U]),
                               cost[i - 1U][j] + omission_cost(character),
                               cost[i][j - 1U] + addition_cost(read_[j - 1U])});
      }
    }
    // Trace the cheapest reading back, noting where each written character landed.
    positions_.resize(rows);
    auto j = static_cast<std::size_t>(std::ranges::min_element(cost[rows]) - cost[rows].begin());
    const auto equal = [](const double left, const double right) { return std::abs(left - right) < 1e-9; };
    for (auto i = rows; i > 0U;) {
      const auto& character = written_.characters[i - 1U];
      if (j > 0U && equal(cost[i][j], cost[i - 1U][j - 1U] + substitution_cost(character, read_[j - 1U]))) {
        positions_[--i] = --j;
      } else if (equal(cost[i][j], cost[i - 1U][j] + omission_cost(character))) {
        positions_[--i] = j;
      } else {
        --j;
      }
    }
  }

  /// The visible characters of bytes [begin, end) of the line.
  [[nodiscard]] Characters written(const std::size_t begin, const std::size_t end) const {
    const auto [first, last] = indexes(begin, end);
    return {written_.characters.begin() + static_cast<std::ptrdiff_t>(first),
            written_.characters.begin() + static_cast<std::ptrdiff_t>(last)};
  }

  /// What OCR read where bytes [begin, end) of the line landed, with a little
  /// room on each side because a lost or extra character shifts the boundary.
  [[nodiscard]] Characters read_at(const std::size_t begin, const std::size_t end) const {
    constexpr std::size_t room = 2;
    const auto [first, last] = indexes(begin, end);
    if (first == last || read_.empty()) return {};
    const auto from = positions_[first] - std::min(positions_[first], room);
    const auto to = std::min(positions_[last - 1U] + 1U + room, read_.size());
    return {read_.begin() + static_cast<std::ptrdiff_t>(from), read_.begin() + static_cast<std::ptrdiff_t>(to)};
  }

 private:
  [[nodiscard]] std::pair<std::size_t, std::size_t> indexes(const std::size_t begin,
                                                            const std::size_t end) const {
    const auto& offsets = written_.offsets;
    return {static_cast<std::size_t>(std::ranges::lower_bound(offsets, begin) - offsets.begin()),
            static_cast<std::size_t>(std::ranges::lower_bound(offsets, end) - offsets.begin())};
  }

  Comparable written_;
  Characters read_;
  std::vector<std::size_t> positions_;
};

// --- Swapped symbols ---------------------------------------------------------

/// Where a line has math: `$...$` spans, or the whole line if it has LaTeX
/// commands, subscripts, or superscripts but no dollar signs.
std::vector<std::pair<std::size_t, std::size_t>> math_spans(const std::string_view line) {
  std::vector<std::pair<std::size_t, std::size_t>> spans;
  if (line.find('$') == std::string_view::npos) {
    if (line.find_first_of("\\_^") != std::string_view::npos) spans.emplace_back(0U, line.size());
    return spans;
  }
  for (auto start = line.find('$'); start != std::string_view::npos;) {
    while (start < line.size() && line[start] == '$') ++start;
    auto end = line.find('$', start);
    if (end == std::string_view::npos) end = line.size();
    spans.emplace_back(start, end);
    if (end == line.size()) break;
    while (end < line.size() && line[end] == '$') ++end;
    start = line.find('$', end);
  }
  return spans;
}

/// A byte range of a line.
struct Span {
  std::size_t begin{0};
  std::size_t end{0};
};

/// Variables in a math span, such as `x`, `A_2`, or `A_{n-1}`: single letters,
/// with any subscript, that are not part of a command or a word and are not a
/// function applied to `(`.
std::vector<Span> symbols_in(const std::string_view line, const std::size_t begin, const std::size_t end) {
  std::vector<Span> symbols;
  for (auto at = begin; at < end;) {
    if (line[at] == '\\' || (is_ascii_letter(line[at]) && at + 1U < end && is_ascii_letter(line[at + 1U]))) {
      ++at;  // Skip a command name or a word.
      while (at < end && is_ascii_letter(line[at])) ++at;
      continue;
    }
    if (!is_ascii_letter(line[at])) {
      ++at;
      continue;
    }
    Span symbol{.begin = at, .end = at + 1U};
    if (symbol.end + 1U < end && line[symbol.end] == '_') {
      symbol.end += 2U;
      if (line[symbol.end - 1U] == '{') {
        for (int depth = 1; symbol.end < end && depth > 0; ++symbol.end) {
          depth += line[symbol.end] == '{' ? 1 : line[symbol.end] == '}' ? -1 : 0;
        }
      }
    }
    at = symbol.end;
    if (at < end && line[at] == '(') continue;  // P(...) is a function, not a variable.
    symbols.push_back(symbol);
  }
  return symbols;
}

/// Separators whose sides cannot be exchanged without changing the meaning.
/// Commas, intersections, and sums are left out: their order does not matter.
bool is_ordered_separator(std::string_view between) {
  static constexpr std::array<std::string_view, 15> separators{
      "|", "\\mid", "-", "/", "\\setminus", "\\to", "\\rightarrow", "<", ">",
      "\\lt", "\\gt", "\\le", "\\leq", "\\ge", "\\geq"};
  while (!between.empty() && between.front() == ' ') between.remove_prefix(1U);
  while (!between.empty() && between.back() == ' ') between.remove_suffix(1U);
  return std::ranges::find(separators, between) != separators.end();
}

/// The smallest parenthesized group around two symbols, with the function
/// letter before it, such as `P(A_2|A_1)`; just the symbols outside any group.
Span enclosing_group(const std::string_view line, const Span& first, const Span& second) {
  auto open = first.begin;
  for (int depth = 0; open-- > 0U;) {
    if (line[open] == ')') ++depth;
    if (line[open] == '(' && depth-- == 0) break;
  }
  auto close = second.end;
  for (int depth = 0; close < line.size(); ++close) {
    if (line[close] == '(') ++depth;
    if (line[close] == ')' && depth-- == 0) break;
  }
  if (open == static_cast<std::size_t>(-1) || close == line.size()) return {first.begin, second.end};
  if (open > 0U && is_ascii_letter(line[open - 1U])) --open;
  return {open, close + 1U};
}

/// OCR must fit the swapped order better by at least this much before the
/// model's order is doubted. It is half a misread character: the swap on a real
/// page, `P(A_1|A_2)` read as `P(A(Ad)`, differs by just that, and on 58 real
/// pages only 7 lines reach it.
constexpr double swap_margin = 0.5;

/// List pairs such as `A_2|A_1` that OCR read in the other order. Each group is
/// compared only with the OCR text the line's reading places it on, because a
/// similar group elsewhere on the line says nothing about this one.
std::vector<std::string> swapped_symbols(const std::string& line, const Reading& reading) {
  std::vector<std::string> swapped;
  const auto whole_line = joined(comparable(line).characters);
  for (const auto& [begin, end] : math_spans(line)) {
    const auto symbols = symbols_in(line, begin, end);
    for (std::size_t index = 0; index + 1U < symbols.size(); ++index) {
      const auto& first = symbols[index];
      const auto& second = symbols[index + 1U];
      const auto first_text = line.substr(first.begin, first.end - first.begin);
      const auto second_text = line.substr(second.begin, second.end - second.begin);
      const auto between = line.substr(first.end, second.begin - first.end);
      if (first_text == second_text || !is_ordered_separator(between)) continue;
      const auto group = enclosing_group(line, first, second);
      const auto exchanged = line.substr(group.begin, first.begin - group.begin) + second_text + between +
                             first_text + line.substr(second.end, group.end - second.end);
      const auto alternative = comparable(exchanged).characters;
      // Where the model wrote both orders, as in Bayes' rule, OCR has both too.
      if (whole_line.find(joined(alternative)) != std::string::npos) continue;
      const auto read = reading.read_at(group.begin, group.end);
      if (read.empty()) continue;
      const auto difference = reading_cost(reading.written(group.begin, group.end), read) -
                              reading_cost(alternative, read);
      if (difference >= swap_margin) swapped.push_back(line.substr(first.begin, second.end - first.begin));
    }
  }
  return swapped;
}

// --- Changed words -----------------------------------------------------------

/// Words this short match some stretch of almost any garbled line.
constexpr std::size_t shortest_checked_word = 4;
/// OCR lines before and after the matched ones that may hold a line's words.
constexpr std::size_t word_reach = 2;
/// Cost per letter above which OCR read nothing like a word.
constexpr double unread_word_cost = 0.6;

/// Plain words outside math, by byte range: runs of ASCII letters, at least
/// `shortest_checked_word` long, not glued to a digit or another script.
std::vector<Span> prose_words(const std::string_view line) {
  const auto spans = math_spans(line);
  const auto in_math = [&](const std::size_t at) {
    return std::ranges::any_of(spans, [&](const auto& span) { return at >= span.first && at < span.second; });
  };
  const auto joins_word = [&](const std::size_t at) {
    return at < line.size() && (is_ascii_letter(line[at]) || (line[at] >= '0' && line[at] <= '9') ||
                                static_cast<unsigned char>(line[at]) >= 0x80U);
  };
  std::vector<Span> words;
  for (std::size_t at = 0; at < line.size();) {
    if (!is_ascii_letter(line[at]) || in_math(at)) {
      ++at;
      continue;
    }
    auto end = at;
    while (end < line.size() && is_ascii_letter(line[end])) ++end;
    const bool plain = (at == 0U || !joins_word(at - 1U)) && !joins_word(end) && line[at - (at > 0U)] != '\\';
    if (plain && end - at >= shortest_checked_word) words.push_back({at, end});
    at = end;
  }
  return words;
}

/// List the prose words that OCR read nothing like where they belong.
std::vector<std::string> unread_words(const std::string& line, const Reading& reading) {
  std::vector<std::string> words;
  for (const auto& [begin, end] : prose_words(line)) {
    const auto word = line.substr(begin, end - begin);
    const auto read = reading.read_at(begin, end);
    if (read.empty()) continue;
    const auto cost = reading_cost(reading.written(begin, end), read) / static_cast<double>(word.size());
    if (cost > unread_word_cost && std::ranges::find(words, word) == words.end()) words.push_back(word);
  }
  return words;
}

// --- Missing lines -----------------------------------------------------------

/// Words of at least `shortest_checked_word` letters, with Cyrillic lookalikes
/// read as Latin.
std::vector<Characters> words_in(const Characters& characters) {
  std::vector<Characters> words;
  Characters word;
  const auto finish = [&] {
    if (word.size() >= shortest_checked_word) words.push_back(word);
    word.clear();
  };
  for (const auto& character : characters) {
    if (const auto letter = letter_shown(character); letter != '\0') {
      word.emplace_back(1U, letter);
    } else {
      finish();
    }
  }
  finish();
  return words;
}

/// An OCR line needs this many words before their absence means anything:
/// garbled math reads as short fragments that match nothing.
constexpr std::size_t fewest_words_in_missing_line = 2;
/// Cost per letter at or below which the suggestion has an OCR line's word.
/// Stricter than for changed words, because the search covers several lines.
constexpr double found_word_cost = 0.35;
/// Suggestion lines searched before and after where an OCR line belongs.
constexpr std::size_t missing_line_reach = 1;

/// Whether the suggestion text where an OCR line belongs has almost none of
/// its words, meaning the model probably left the line out.
bool is_missing(const Characters& draft_line, const Characters& suggestion) {
  const auto words = words_in(draft_line);
  if (words.size() < fewest_words_in_missing_line) return false;
  const auto found = std::ranges::count_if(words, [&](const auto& word) {
    return reading_cost(word, suggestion) <= found_word_cost * static_cast<double>(word.size());
  });
  // Allow one word in three to match by chance.
  return static_cast<std::size_t>(found) * 3U < words.size();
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
<p>Highlighted lines differ from what OCR read on the page: a number or comparison sign OCR
did not read, two symbols OCR read in the other order, a word OCR read nothing like, or an
OCR line the suggestion lacks. Check those first. <strong>Other lines can be wrong too:</strong>
OCR garbles handwriting, so small changes to words and symbols, a wrong 1, and many missing
lines are not detected.</p>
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
  const auto suggestion_lines = split_lines(suggestion);
  const auto [characters, features] = prepare(suggestion_lines);
  const auto evidence = find_evidence(draft_features, features);

  std::vector<SuggestionFlag> flags(characters.size());
  for (std::size_t line = 0; line < characters.size(); ++line) {
    auto& flag = flags[line];
    flag.line = line + 1U;
    std::vector<const Characters*> read_there;
    for (const auto index : evidence[line]) {
      read_there.push_back(&draft_characters[index]);
      flag.draft_lines.push_back(draft_lines[index]);
    }
    flag.unmatched = unmatched_characters(characters[line], read_there);
    if (evidence[line].empty()) continue;
    // Line alignment is rough, so the reading may also use nearby OCR lines.
    const auto first = evidence[line].front() - std::min(evidence[line].front(), word_reach);
    const auto last = std::min(evidence[line].back() + word_reach, draft_lines.size() - 1U);
    Characters nearby;
    for (auto index = first; index <= last; ++index) {
      std::ranges::copy(comparable(draft_lines[index]).characters, std::back_inserter(nearby));
    }
    const Reading reading(comparable(suggestion_lines[line]), std::move(nearby));
    flag.swapped = swapped_symbols(suggestion_lines[line], reading);
    flag.words = unread_words(suggestion_lines[line], reading);
  }

  // An OCR line the suggestion lacks is reported after the suggestion line
  // that the OCR line before it matched.
  const auto matches = align(draft_features, features);
  std::size_t place = 0;
  for (std::size_t index = 0; index < draft_lines.size() && !characters.empty(); ++index) {
    if (matches[index]) place = *matches[index];
    // Look for its words from the line before to the line after its neighbors'.
    auto next = characters.size() - 1U;
    for (auto later = index + 1U; later < matches.size(); ++later) {
      if (matches[later]) {
        next = *matches[later];
        break;
      }
    }
    Characters around;
    const auto from = place - std::min(place, missing_line_reach);
    const auto to = std::min(std::max(next, place) + missing_line_reach, characters.size() - 1U);
    for (auto line = from; line <= to; ++line) {
      std::ranges::copy(comparable(suggestion_lines[line]).characters, std::back_inserter(around));
    }
    if (is_missing(draft_characters[index], around)) flags[place].missing.push_back(draft_lines[index]);
  }

  std::erase_if(flags, [](const SuggestionFlag& flag) {
    return flag.unmatched.empty() && flag.swapped.empty() && flag.words.empty() && flag.missing.empty();
  });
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
      html << "<li class=\"flag\">" << escape_html(lines[index]);
      const auto reason = [&](const std::string_view label, const std::vector<std::string>& items,
                              const std::string_view separator) {
        if (items.empty()) return;
        html << "<span class=\"why\">" << label;
        for (std::size_t i = 0; i < items.size(); ++i) {
          html << (i == 0U ? " " : separator) << escape_html(items[i]);
        }
        html << "</span>";
      };
      reason("Not in OCR:", flag->unmatched, " ");
      reason("OCR has the other order:", flag->swapped, ", ");
      reason("OCR read nothing like:", flag->words, ", ");
      if (!flag->unmatched.empty() || !flag->swapped.empty() || !flag->words.empty()) {
        html << "<span class=\"why\">OCR read: ";
        if (flag->draft_lines.empty()) html << "nothing here";
        for (std::size_t i = 0; i < flag->draft_lines.size(); ++i) {
          html << (i == 0U ? "" : " / ") << escape_html(flag->draft_lines[i]);
        }
        html << "</span>";
      }
      reason("Missing after this line? OCR read:", flag->missing, " / ");
      html << "</li>\n";
    }
    html << "</ol>\n</section>\n";
  }
  html << "</body>\n</html>\n";
  return html.str();
}

}  // namespace kc::review
