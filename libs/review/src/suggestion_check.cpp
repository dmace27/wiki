#include "kc/review/suggestion_check.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <map>
#include <numeric>
#include <optional>
#include <sstream>
#include <utility>

namespace kc::review {
namespace {

/// Characters of one line, each a whole UTF-8 sequence.
using Characters = std::vector<std::string>;
/// How often each character and each pair of neighbors occurs in a line.
using Features = std::map<std::string, int>;

// --- Limits --------------------------------------------------------------------
//
// Comparing two texts takes work proportional to the product of their lengths.
// A handwritten page has a few thousand characters, but a model stuck repeating
// itself, or a wrong text layer, can produce far more. The limits count work
// instead of time, so a page gets the same flags on every machine.

/// Longest draft or suggestion that is compared at all.
constexpr std::size_t longest_text_bytes = 64U * 1024U;
/// Work allowed for matching the lines of one page with each other.
constexpr std::size_t line_matching_work = 20'000'000;
/// Work allowed on one page for symbol and word checks, and again for missing
/// lines. It also bounds the largest alignment table, at one byte per unit.
constexpr std::size_t character_matching_work = 20'000'000;
/// OCR text repeated with one flag and with all flags of a page, in bytes.
/// Unmatched OCR text belongs to many suggestion lines, so copying all of it for
/// each could fill memory.
constexpr std::size_t longest_shown_draft = 2000;
constexpr std::size_t longest_shown_draft_on_page = 1024U * 1024U;

/// Work left for a group of checks. A check that does not fit is refused, but a
/// smaller one after it may still run.
class WorkBudget {
 public:
  explicit WorkBudget(const std::size_t work) : left_(work) {}

  /// Take the work for a check, or return false if the check must be skipped.
  [[nodiscard]] bool spend(const std::size_t work) {
    if (work > left_) return false;
    left_ -= work;
    return true;
  }

 private:
  std::size_t left_;
};

/// Steps to compare two texts. Counting one extra character on each side makes
/// comparisons with empty text cost something too.
std::size_t comparison_work(const std::size_t left, const std::size_t right) {
  return (left + 1U) * (right + 1U);
}

/// Indexes from cheapest to most expensive, so that a few huge lines cannot use
/// up the budget of the ordinary ones.
std::vector<std::size_t> cheapest_first(const std::vector<std::size_t>& work) {
  std::vector<std::size_t> order(work.size());
  std::iota(order.begin(), order.end(), std::size_t{0});
  std::ranges::stable_sort(order, {}, [&](const std::size_t index) { return work[index]; });
  return order;
}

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
/// Returns nothing if the page has too many or too long lines to match.
std::optional<std::vector<std::optional<std::size_t>>> align(const std::vector<Features>& draft,
                                              const std::vector<Features>& suggestion) {
  enum class Step : std::uint8_t { skip_draft_line, next_suggestion_line, match };
  const auto rows = draft.size();
  const auto columns = suggestion.size();
  const auto feature_count = [](const std::vector<Features>& lines) {
    std::size_t count = 0;
    for (const auto& line : lines) count += line.size();
    return count;
  };
  // Every pair of lines is compared, feature by feature.
  const auto work = comparison_work(rows, columns) + rows * feature_count(suggestion) +
                    columns * feature_count(draft);
  if (work > line_matching_work) return std::nullopt;
  // best[j] is the highest total for draft lines from i and suggestion lines
  // from j; below[j] is the same for draft lines from i + 1.
  std::vector best(columns + 1U, 0.0);
  std::vector below(columns + 1U, 0.0);
  std::vector<Step> steps(rows * (columns + 1U), Step::skip_draft_line);
  for (auto i = rows; i-- > 0U;) {
    std::swap(best, below);
    for (auto j = columns + 1U; j-- > 0U;) {
      auto& step = steps[i * (columns + 1U) + j];
      best[j] = below[j];
      if (j == columns) continue;
      if (best[j + 1U] > best[j]) {
        best[j] = best[j + 1U];
        step = Step::next_suggestion_line;
      }
      const auto score = similarity(draft[i], suggestion[j]);
      if (score >= minimum_similarity && score + below[j] >= best[j]) {
        best[j] = score + below[j];
        step = Step::match;
      }
    }
  }
  std::vector<std::optional<std::size_t>> matches(rows);
  for (std::size_t i = 0, j = 0; i < rows;) {
    switch (steps[i * (columns + 1U) + j]) {
      case Step::next_suggestion_line: ++j; break;
      case Step::match: matches[i] = j; ++i; break;
      case Step::skip_draft_line: ++i; break;
    }
  }
  return matches;
}

/// Draft lines [first, end).
struct LineRange {
  std::size_t first{0};
  std::size_t end{0};

  [[nodiscard]] bool empty() const { return first == end; }
};

/// For each draft line, the first suggestion line matched by it or a later one,
/// or `none` if there is none. The extra last element is always `none`.
std::vector<std::size_t> following_matches(const std::vector<std::optional<std::size_t>>& matches,
                                           const std::size_t none) {
  std::vector following(matches.size() + 1U, none);
  for (auto i = matches.size(); i-- > 0U;) following[i] = matches[i].value_or(following[i + 1U]);
  return following;
}

/// List the draft lines that may show the same writing as each suggestion line.
/// An unmatched draft line, often half of a stacked fraction, counts for every
/// suggestion line between its matched neighbors, so it cannot cause a flag.
/// Matches are in reading order, so these draft lines are always consecutive.
std::vector<LineRange> find_evidence(const std::vector<std::optional<std::size_t>>& matches,
                                     const std::size_t suggestion_lines) {
  std::vector<LineRange> evidence(suggestion_lines);
  if (suggestion_lines == 0U) return evidence;
  const auto following = following_matches(matches, suggestion_lines - 1U);
  std::size_t previous = 0;
  for (std::size_t i = 0; i < matches.size(); ++i) {
    if (matches[i]) previous = *matches[i];
    for (auto line = previous; line <= following[i]; ++line) {
      if (evidence[line].empty()) evidence[line].first = i;
      evidence[line].end = i + 1U;
    }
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

/// How often each digit and comparison sign occurs in a range of draft lines.
/// Running totals answer this without rereading the lines, which matters when
/// many suggestion lines share a long stretch of unmatched OCR text.
class DraftCounts {
 public:
  explicit DraftCounts(const std::vector<Characters>& lines) : totals_(1U) {
    for (const auto& line : lines) {
      auto total = totals_.back();
      for (std::size_t digit = 0; digit < digits; ++digit) {
        total[digit] += count_digit(line, std::string(1U, static_cast<char>('0' + digit)));
      }
      for (std::size_t sign = 0; sign < comparison_signs.size(); ++sign) {
        total[digits + sign] += static_cast<int>(std::ranges::count(line, comparison_signs[sign]));
      }
      totals_.push_back(total);
    }
  }

  [[nodiscard]] int digit(const std::string& character, const LineRange& lines) const {
    return count(static_cast<std::size_t>(character[0] - '0'), lines);
  }

  [[nodiscard]] int sign(const std::string& character, const LineRange& lines) const {
    const auto index = std::ranges::find(comparison_signs, character) - comparison_signs.begin();
    return count(digits + static_cast<std::size_t>(index), lines);
  }

  [[nodiscard]] bool has_any_sign(const LineRange& lines) const {
    return std::ranges::any_of(comparison_signs, [&](const auto sign_text) {
      return sign(std::string(sign_text), lines) > 0;
    });
  }

 private:
  static constexpr std::size_t digits = 10;

  [[nodiscard]] int count(const std::size_t index, const LineRange& lines) const {
    return totals_[lines.end][index] - totals_[lines.first][index];
  }

  /// totals_[i] counts the lines before i: ten digits, then the signs.
  std::vector<std::array<int, digits + comparison_signs.size()>> totals_;
};

/// List the digits and signs in `line` that its draft lines do not account for.
std::vector<std::string> unmatched_characters(const Characters& line, const DraftCounts& draft,
                                              const LineRange& evidence) {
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
    if (draft.digit(digit, evidence) < needed) unmatched.push_back(digit);
  }
  // OCR often loses a sign completely. Only a different one is a disagreement.
  if (draft.has_any_sign(evidence)) {
    for (const auto& sign : signs) {
      if (draft.sign(sign, evidence) == 0) unmatched.push_back(sign);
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
///
/// Costs need only two rows at a time. Tracing the reading back needs one step,
/// a byte, for each pair of characters, so callers must check `comparison_work`
/// against a budget first.
class Reading {
 public:
  Reading(Comparable written, Characters read) : written_(std::move(written)), read_(std::move(read)) {
    enum class Step : std::uint8_t { substitute, omit, add };
    const auto rows = written_.characters.size();
    const auto columns = read_.size();
    const auto width = columns + 1U;
    // current[j]: cheapest reading of the first i written characters that ends
    // at read character j, as in reading_cost. steps has the last step of each;
    // the first row, before any written character, needs none.
    std::vector previous(width, 0.0);
    std::vector current(width, 0.0);
    std::vector<Step> steps(rows * width, Step::omit);
    for (std::size_t i = 0; i < rows; ++i) {
      const auto& character = written_.characters[i];
      const auto omission = omission_cost(character);
      current[0] = previous[0] + omission;
      for (std::size_t j = 1; j <= columns; ++j) {
        const auto substituted = previous[j - 1U] + substitution_cost(character, read_[j - 1U]);
        const auto omitted = previous[j] + omission;
        const auto added = current[j - 1U] + addition_cost(read_[j - 1U]);
        current[j] = std::min({substituted, omitted, added});
        // All costs are multiples of a quarter, so they compare exactly.
        steps[i * width + j] = substituted <= current[j] ? Step::substitute
                               : omitted <= current[j]   ? Step::omit
                                                         : Step::add;
      }
      std::swap(previous, current);
    }
    // Trace the cheapest reading back, noting where each written character landed.
    positions_.resize(rows);
    auto j = static_cast<std::size_t>(std::ranges::min_element(previous) - previous.begin());
    for (auto i = rows; i > 0U;) {
      switch (steps[(i - 1U) * width + j]) {
        case Step::substitute: positions_[--i] = --j; break;
        case Step::omit: positions_[--i] = j; break;
        case Step::add: --j; break;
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
/// similar group elsewhere on the line says nothing about this one. Returns
/// nothing if the budget runs out.
std::optional<std::vector<std::string>> swapped_symbols(const std::string& line, const Reading& reading,
                                                        WorkBudget& budget) {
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
      // Each pair reads the whole line a few times to build the other order.
      if (!budget.spend(line.size())) return std::nullopt;
      const auto group = enclosing_group(line, first, second);
      const auto exchanged = line.substr(group.begin, first.begin - group.begin) + second_text + between +
                             first_text + line.substr(second.end, group.end - second.end);
      const auto alternative = comparable(exchanged).characters;
      // Where the model wrote both orders, as in Bayes' rule, OCR has both too.
      if (whole_line.find(joined(alternative)) != std::string::npos) continue;
      const auto read = reading.read_at(group.begin, group.end);
      if (read.empty()) continue;
      if (!budget.spend(2U * comparison_work(alternative.size(), read.size()))) return std::nullopt;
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
    // Spans are in order, so only the first one that ends after `at` can hold it.
    const auto span = std::ranges::upper_bound(spans, at, {}, [](const auto& item) { return item.second; });
    return span != spans.end() && at >= span->first;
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

/// List the prose words that OCR read nothing like where they belong. Returns
/// nothing if the budget runs out.
std::optional<std::vector<std::string>> unread_words(const std::string& line, const Reading& reading,
                                                     WorkBudget& budget) {
  std::vector<std::string> words;
  for (const auto& [begin, end] : prose_words(line)) {
    const auto word = line.substr(begin, end - begin);
    const auto read = reading.read_at(begin, end);
    if (read.empty()) continue;
    if (!budget.spend(comparison_work(word.size(), read.size()))) return std::nullopt;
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

/// Whether the suggestion text where an OCR line belongs has almost none of the
/// line's words, meaning the model probably left the line out.
bool is_missing(const std::vector<Characters>& words, const Characters& suggestion) {
  const auto found = std::ranges::count_if(words, [&](const auto& word) {
    return reading_cost(word, suggestion) <= found_word_cost * static_cast<double>(word.size());
  });
  // Allow one word in three to match by chance.
  return static_cast<std::size_t>(found) * 3U < words.size();
}

// --- Checking a page -----------------------------------------------------------

/// One text of a page, prepared for every check.
struct PreparedText {
  explicit PreparedText(std::vector<std::string> text_lines) : lines(std::move(text_lines)), lengths(1U) {
    for (const auto& line : lines) {
      characters.push_back(visible_characters(line));
      features.push_back(features_of(characters.back()));
      comparables.push_back(comparable(line));
      lengths.push_back(lengths.back() + comparables.back().characters.size());
    }
  }

  /// Number of comparable characters in a range of lines.
  [[nodiscard]] std::size_t length(const LineRange& range) const {
    return lengths[range.end] - lengths[range.first];
  }

  /// The comparable characters in a range of lines.
  [[nodiscard]] Characters text(const LineRange& range) const {
    Characters result;
    result.reserve(length(range));
    for (auto line = range.first; line < range.end; ++line) {
      std::ranges::copy(comparables[line].characters, std::back_inserter(result));
    }
    return result;
  }

  std::vector<std::string> lines;
  std::vector<Characters> characters;
  std::vector<Features> features;
  std::vector<Comparable> comparables;
  std::vector<std::size_t> lengths;  ///< Comparable characters before each line.
};

/// Check the order of symbols and the words on every suggestion line, noting
/// lines whose checks do not fit the page's budget.
void check_readings(const PreparedText& draft, const PreparedText& suggestion,
                    const std::vector<LineRange>& evidence, SuggestionCheck& check) {
  std::vector<LineRange> nearby(evidence.size());
  std::vector<std::size_t> work(evidence.size());
  for (std::size_t line = 0; line < evidence.size(); ++line) {
    if (evidence[line].empty()) continue;
    // Line alignment is rough, so the reading may also use nearby OCR lines.
    nearby[line] = {.first = evidence[line].first - std::min(evidence[line].first, word_reach),
                    .end = std::min(evidence[line].end + word_reach, draft.lines.size())};
    work[line] = comparison_work(suggestion.comparables[line].characters.size(), draft.length(nearby[line]));
  }
  WorkBudget budget(character_matching_work);
  for (const auto line : cheapest_first(work)) {
    if (nearby[line].empty() || suggestion.comparables[line].characters.empty()) continue;
    if (budget.spend(work[line])) {
      const Reading reading(suggestion.comparables[line], draft.text(nearby[line]));
      auto swapped = swapped_symbols(suggestion.lines[line], reading, budget);
      auto words = unread_words(suggestion.lines[line], reading, budget);
      const bool finished = swapped && words;
      if (swapped) check.flags[line].swapped = std::move(*swapped);
      if (words) check.flags[line].words = std::move(*words);
      if (finished) continue;
    }
    check.unchecked.lines.push_back(line + 1U);
  }
  std::ranges::sort(check.unchecked.lines);
}

/// Report each OCR line the suggestion lacks after the suggestion line that the
/// OCR line before it matched, counting lines that do not fit the page's budget.
void find_missing_lines(const PreparedText& draft, const PreparedText& suggestion,
                        const std::vector<std::optional<std::size_t>>& matches, SuggestionCheck& check) {
  if (suggestion.lines.empty()) return;
  const auto last_line = suggestion.lines.size() - 1U;
  const auto following = following_matches(matches, last_line);
  const auto count = draft.lines.size();
  std::vector<std::vector<Characters>> words(count);
  std::vector<std::size_t> places(count);
  std::vector<LineRange> around(count);
  std::vector<std::size_t> work(count);
  std::size_t place = 0;
  for (std::size_t index = 0; index < count; ++index) {
    if (matches[index]) place = *matches[index];
    places[index] = place;
    words[index] = words_in(draft.characters[index]);
    // Look for its words from the line before to the line after its neighbors'.
    around[index] = {.first = place - std::min(place, missing_line_reach),
                     .end = std::min(std::max(following[index + 1U], place) + missing_line_reach, last_line) + 1U};
    std::size_t letters = 0;
    for (const auto& word : words[index]) letters += word.size();
    work[index] = comparison_work(letters, suggestion.length(around[index]));
  }
  WorkBudget budget(character_matching_work);
  std::vector<bool> missing(count);
  for (const auto index : cheapest_first(work)) {
    if (words[index].size() < fewest_words_in_missing_line) continue;
    if (budget.spend(work[index])) {
      missing[index] = is_missing(words[index], suggestion.text(around[index]));
    } else {
      ++check.unchecked.draft_lines;
    }
  }
  for (std::size_t index = 0; index < count; ++index) {
    if (missing[index]) check.flags[places[index]].missing.push_back(draft.lines[index]);
  }
}

/// Copy draft lines to show with a flag, cutting very long text off with "…".
/// `page_left` is what the page's flags may still show.
std::vector<std::string> shown_draft(const std::vector<std::string>& lines, const LineRange& range,
                                     std::size_t& page_left) {
  std::vector<std::string> shown;
  const auto allowed = std::min(longest_shown_draft, page_left);
  auto left = allowed;
  for (auto index = range.first; index < range.end; ++index) {
    const auto& line = lines[index];
    if (line.size() > left) {
      auto end = left;
      while (end > 0U && (static_cast<unsigned char>(line[end]) & 0xC0U) == 0x80U) --end;
      shown.push_back(line.substr(0U, end) + "…");
      left -= end;
      break;
    }
    shown.push_back(line);
    left -= line.size();
  }
  page_left -= allowed - left;
  return shown;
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

SuggestionCheck check_suggestion(const std::string_view draft, const std::string_view suggestion) {
  SuggestionCheck check;
  if (std::max(draft.size(), suggestion.size()) > longest_text_bytes) {
    check.unchecked.page = true;
    return check;
  }
  auto draft_lines = split_lines(draft);
  std::erase_if(draft_lines, [](const auto& line) {
    return line.find_first_not_of(" \t") == std::string::npos;
  });
  const PreparedText read(std::move(draft_lines));
  const PreparedText written(split_lines(suggestion));
  const auto matches = align(read.features, written.features);
  if (!matches) {
    check.unchecked.page = true;
    return check;
  }
  const auto evidence = find_evidence(*matches, written.lines.size());

  // Digits and signs are only counted, so they are checked on every line.
  const DraftCounts counts(read.characters);
  check.flags.resize(written.lines.size());
  for (std::size_t line = 0; line < written.lines.size(); ++line) {
    check.flags[line].line = line + 1U;
    check.flags[line].unmatched = unmatched_characters(written.characters[line], counts, evidence[line]);
  }
  check_readings(read, written, evidence, check);
  find_missing_lines(read, written, *matches, check);

  std::erase_if(check.flags, [](const SuggestionFlag& flag) {
    return flag.unmatched.empty() && flag.swapped.empty() && flag.words.empty() && flag.missing.empty();
  });
  auto page_left = longest_shown_draft_on_page;
  for (auto& flag : check.flags) {
    flag.draft_lines = shown_draft(read.lines, evidence[flag.line - 1U], page_left);
  }
  return check;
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
    } else if (page.unchecked.page) {
      html << "This page has too much text to compare with OCR, so nothing is highlighted. "
              "Check every line.";
    } else {
      html << page.flags.size() << " line(s) to check first.";
      if (!page.unchecked.lines.empty()) {
        html << " On " << page.unchecked.lines.size()
             << " line(s), marked below, only numbers and comparison signs were compared, "
                "because the page has too much text.";
      }
      if (page.unchecked.draft_lines != 0U) {
        html << " " << page.unchecked.draft_lines
             << " OCR line(s) were not looked for in the suggestion, because the page has too much "
                "text. Check that nothing is missing.";
      }
    }
    html << "</p>\n<img src=\"" << escape_html(page.image_file) << "\" alt=\"Page "
         << page.page_number << "\">\n<ol>\n";
    const auto lines = split_lines(page.suggestion);
    for (std::size_t index = 0; index < lines.size(); ++index) {
      const auto flag = std::ranges::find(page.flags, index + 1U, &SuggestionFlag::line);
      const std::string_view limited =
          std::ranges::binary_search(page.unchecked.lines, index + 1U)
              ? "<span class=\"why\">Too much text: order and words were not compared.</span>"
              : "";
      if (flag == page.flags.end()) {
        html << "<li>" << escape_html(lines[index]) << limited << "</li>\n";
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
      html << limited << "</li>\n";
    }
    html << "</ol>\n</section>\n";
  }
  html << "</body>\n</html>\n";
  return html.str();
}

}  // namespace kc::review
