#include "kc/domain/markdown.hpp"

#include "kc/domain/concept.hpp"

#include <utf8proc.h>

#include <algorithm>
#include <cctype>
#include <ranges>
#include <regex>
#include <set>
#include <stdexcept>
#include <utility>

namespace kc::domain {
namespace {

/// Fold prose without letting continuation lines become Markdown structures.
std::string inline_text(const std::string_view text) {
  std::string output;
  bool pending_space = false;
  for (std::size_t offset = 0; offset < text.size();) {
    utf8proc_int32_t scalar = 0;
    const auto length = utf8proc_iterate(
        reinterpret_cast<const utf8proc_uint8_t*>(text.data() + offset),
        static_cast<utf8proc_ssize_t>(text.size() - offset), &scalar);
    if (length <= 0) {
      throw std::invalid_argument("Markdown text must be valid UTF-8");
    }
    const auto category = utf8proc_category(scalar);
    const bool whitespace = scalar == '\n' || scalar == '\r' || scalar == '\t' ||
        category == UTF8PROC_CATEGORY_ZS || category == UTF8PROC_CATEGORY_ZL ||
        category == UTF8PROC_CATEGORY_ZP;
    if (whitespace) {
      pending_space = !output.empty();
    } else {
      if (category == UTF8PROC_CATEGORY_CC || category == UTF8PROC_CATEGORY_CF) {
        throw std::invalid_argument("Markdown text must not contain control or format characters");
      }
      if (pending_space) {
        output.push_back(' ');
        pending_space = false;
      }
      output.append(text.substr(offset, static_cast<std::size_t>(length)));
    }
    offset += static_cast<std::size_t>(length);
  }
  return output;
}

bool ascii_alpha(const char character) {
  return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
}

bool ascii_digit(const char character) { return character >= '0' && character <= '9'; }

bool ascii_alnum(const char character) { return ascii_alpha(character) || ascii_digit(character); }

/// Byte at `index`, or NUL outside the text. Folded text never contains NUL,
/// so NUL stands for "start or end of text" in the neighbor checks below.
char at(const std::string_view text, const std::size_t index) {
  return index < text.size() ? text[index] : '\0';
}

char before(const std::string_view text, const std::size_t index) {
  return index == 0U ? '\0' : text[index - 1U];
}

bool starts_with_ignoring_case(const std::string_view text, const std::size_t index,
                               const std::string_view prefix) {
  if (text.size() - std::min(index, text.size()) < prefix.size()) {
    return false;
  }
  for (std::size_t offset = 0; offset < prefix.size(); ++offset) {
    const auto character = text[index + offset];
    const auto lower = character >= 'A' && character <= 'Z'
                           ? static_cast<char>(character - 'A' + 'a') : character;
    if (lower != prefix[offset]) {
      return false;
    }
  }
  return true;
}

/// Appends folded plain text with the fewest backslashes that keep it literal.
///
/// The text is one line that the writer places at the start of a paragraph or
/// list item, after `## `, or after ` — `. A character is escaped only when, at
/// its position, it could start CommonMark, GFM, or Obsidian syntax: block
/// markers at the start, emphasis, code, links, wiki links, embeds, footnotes,
/// HTML, entities, autolinks, tags, block IDs, comments, highlights, and math.
/// Ordinary prose punctuation such as `, . ; ' ( ) = / | ?` is left alone.
class PlainEscaper {
 public:
  explicit PlainEscaper(const std::string_view text) : text_(text) {}

  /// Append the character at `index` and return the next index to visit.
  std::size_t append(std::string& output, std::size_t index) {
    const auto character = text_[index];
    const auto previous = before(text_, index);
    const auto next = at(text_, index + 1U);
    if (character == ' ') {
      in_link_like_ = false;
    }
    if (index == 0U && append_line_start(output)) {
      return next_index_;
    }
    // Bare URLs and www. hosts autolink in GFM and Obsidian. Breaking the
    // scheme separator and every dot or slash of that word keeps it plain.
    if (character == ':' && next == '/' && at(text_, index + 2U) == '/') {
      output += "\\:\\/\\/";
      in_link_like_ = true;
      return index + 3U;
    }
    if (!ascii_alnum(previous) && starts_with_ignoring_case(text_, index, "www.")) {
      output.append(text_.substr(index, 3U));
      output += "\\.";
      in_link_like_ = true;
      return index + 4U;
    }
    if (needs_escape(character, previous, next)) {
      output.push_back('\\');
    }
    output.push_back(character);
    return index + 1U;
  }

 private:
  /// Block syntax can start only at the very first character of the line.
  /// Returns true after writing the escaped prefix and setting next_index_.
  bool append_line_start(std::string& output) {
    const auto first = text_.front();
    if (first == '-' || first == '+' || first == '>') {
      output.push_back('\\');
      output.push_back(first);
      next_index_ = 1U;
      return true;
    }
    // "1. " or "1) " would start an ordered list; CommonMark allows 1-9 digits.
    std::size_t digits = 0;
    while (digits < text_.size() && ascii_digit(text_[digits])) {
      ++digits;
    }
    const auto marker = at(text_, digits);
    const auto after = at(text_, digits + 1U);
    if (digits > 0U && digits <= 9U && (marker == '.' || marker == ')') &&
        (after == ' ' || after == '\0')) {
      output.append(text_.substr(0, digits));
      output.push_back('\\');
      output.push_back(marker);
      next_index_ = digits + 1U;
      return true;
    }
    return false;
  }

  [[nodiscard]] bool needs_escape(const char character, const char previous,
                                  const char next) const {
    switch (character) {
      case '\\':  // Would escape the next character or end a line.
      case '`':   // Code spans and fences.
      case '*':   // Emphasis (an accepted *pair* is written before this point).
      case '~':   // Strikethrough and tilde fences.
      case '[':   // Links, wiki links, embeds, footnotes, and task boxes.
      case ']':   // Ends link text, including the writer's source labels.
      case '$':   // Math; only validated spans are written unescaped.
        return true;
      case '_':  // Underscore emphasis cannot open or close inside a word.
        return !(ascii_alnum(previous) && ascii_alnum(next));
      case '=':  // ==highlight==
      case '%':  // %%comment%%
        return previous == character || next == character;
      case '<':  // HTML tags, comments, declarations, and autolinks.
        return ascii_alpha(next) || next == '/' || next == '!' || next == '?';
      case '&':  // Entity and numeric character references.
        return ascii_alnum(next) || next == '#';
      case '#':  // Obsidian tags and ATX heading closing sequences.
        return !ascii_alnum(previous);
      case '^':  // Obsidian block IDs follow whitespace.
        return previous == ' ' || previous == '\0';
      case '@':  // GFM email autolinks.
        return (ascii_alnum(previous) || previous == '.' || previous == '-' ||
                previous == '_' || previous == '+') && ascii_alnum(next);
      case '.':
      case '/':
        return in_link_like_;
      default:
        return false;
    }
  }

  std::string_view text_;
  std::size_t next_index_{0};
  bool in_link_like_{false};
};

/// Commands that make MathJax emit links, HTML attributes, or resource
/// requests, or that define macros. Spans that use them are rejected.
bool forbidden_math_command(const std::string_view name) {
  static const std::set<std::string_view> forbidden{
      "href", "url", "html", "htmlClass", "htmlData", "htmlId", "htmlStyle",
      "class", "cssId", "style", "require", "unicode", "includegraphics",
      "input", "include", "def", "gdef", "edef", "xdef", "let", "futurelet",
      "newcommand", "renewcommand", "providecommand", "newenvironment",
      "renewenvironment", "mmlToken", "toggle", "mathtip", "texttip", "verb",
      "csname", "expandafter", "catcode", "special", "write", "immediate"};
  return forbidden.contains(name);
}

/// Throws when a math span could do more than typeset a formula.
void check_math(const std::string_view math) {
  if (math.size() > 1000U) {
    throw std::invalid_argument("inline math must be at most 1000 bytes");
  }
  for (std::size_t index = 0; index < math.size(); ++index) {
    const auto character = math[index];
    const auto next = at(math, index + 1U);
    if ((character == '[' && next == '[') || (character == ']' && next == ']')) {
      throw std::invalid_argument("inline math must not contain wiki-link brackets");
    }
    if (character == '`' || (character == '<' && (ascii_alpha(next) || next == '/' ||
                                                   next == '!' || next == '?'))) {
      throw std::invalid_argument("inline math must not contain code or HTML");
    }
    if (character == '&' && (ascii_alnum(next) || next == '#')) {
      throw std::invalid_argument("inline math must not contain character references");
    }
    if (character == '%') {
      throw std::invalid_argument("inline math must write a percent sign as \\%");
    }
    if ((character == ':' && math.substr(index).starts_with("://")) ||
        starts_with_ignoring_case(math, index, "www.")) {
      throw std::invalid_argument("inline math must not contain URLs");
    }
    if (character == '\\') {
      std::size_t end = index + 1U;
      while (end < math.size() && ascii_alpha(math[end])) {
        ++end;
      }
      const auto name = math.substr(index + 1U, end - index - 1U);
      if (forbidden_math_command(name)) {
        throw std::invalid_argument("inline math must not use \\" + std::string(name));
      }
      // Skip the command name, or the single escaped symbol such as \% or \\.
      index = name.empty() ? index + 1U : end - 1U;
    }
  }
}

/// Length of the `$...$` span that starts at `open`, or 0 when this dollar
/// sign is not a delimiter. Pairing follows the rules Obsidian and Pandoc
/// share: the opener is followed and the closer preceded by a non-space, the
/// closer is not followed by a digit, and `$$` (display math) is never paired.
/// A dollar written as `\$` inside the span would be ambiguous, so it ends the
/// attempt and the opener stays a literal dollar sign.
std::size_t math_span_length(const std::string_view text, const std::size_t open) {
  const auto first = at(text, open + 1U);
  if (before(text, open) == '$' || first == '$' || first == ' ' || first == '\0') {
    return 0U;
  }
  for (auto index = open + 1U; index < text.size(); ++index) {
    if (text[index] == '\\') {
      if (at(text, index + 1U) == '$') {
        return 0U;
      }
      ++index;
      continue;
    }
    if (text[index] == '$') {
      if (text[index - 1U] == ' ' || ascii_digit(at(text, index + 1U)) ||
          at(text, index + 1U) == '$') {
        return 0U;
      }
      return index - open + 1U;
    }
  }
  return 0U;
}

/// Length of an `*emphasis*` or `**strong**` pair at `open`, or 0. Models use
/// these for variables and terms; rendering them keeps `*k*` from showing up
/// literally. The pair must sit at word boundaries and hold no further `*`.
std::size_t emphasis_length(const std::string_view text, const std::size_t open) {
  std::size_t run = 0;
  while (at(text, open + run) == '*') {
    ++run;
  }
  const auto content = open + run;
  if (run > 2U || ascii_alnum(before(text, open)) || at(text, content) == ' ' ||
      at(text, content) == '\0') {
    return 0U;
  }
  const auto close = text.find('*', content);
  if (close == std::string_view::npos || close - content > 256U || text[close - 1U] == ' ') {
    return 0U;
  }
  for (std::size_t offset = 0; offset < run; ++offset) {
    if (at(text, close + offset) != '*') {
      return 0U;
    }
  }
  const auto after = at(text, close + run);
  if (after == '*' || ascii_alnum(after)) {
    return 0U;
  }
  return close + run - open;
}

/// Converts `<sup>k</sup>` and `<sub>k</sub>` with short, plain content to
/// math, which Obsidian renders as a superscript or subscript. Returns the
/// consumed length (0 when the text is not such a tag) and fills `math`.
std::size_t script_tag_length(const std::string_view text, const std::size_t open,
                              std::string& math) {
  for (const auto& [tag, prefix] : {std::pair{std::string_view("sup"), '^'},
                                    std::pair{std::string_view("sub"), '_'}}) {
    const auto opening = "<" + std::string(tag) + ">";
    const auto closing = "</" + std::string(tag) + ">";
    if (!starts_with_ignoring_case(text, open, opening)) {
      continue;
    }
    const auto content = open + opening.size();
    std::size_t end = content;
    while (end < text.size() && end - content <= 32U &&
           (ascii_alnum(text[end]) || std::string_view("+-=., ()").contains(text[end]))) {
      ++end;
    }
    const auto after = end + closing.size();
    if (end == content || end - content > 32U || text[content] == ' ' ||
        text[end - 1U] == ' ' || !starts_with_ignoring_case(text, end, closing) ||
        before(text, open) == '$' || at(text, after) == '$' || ascii_digit(at(text, after))) {
      return 0U;
    }
    math = "$" + std::string(1, prefix) + "{" + std::string(text.substr(content, end - content)) + "}$";
    return after - open;
  }
  return 0U;
}

/// A wiki link that replaces folded text [begin, end) with `markdown`.
struct PlannedLink {
  std::size_t begin{0};
  std::size_t end{0};
  std::string markdown;
};

/// How render_inline treats each folded byte, recorded for link planning:
/// plain top-level prose, plain content of emphasis pair N (N > 0), or markup
/// that must stay intact (math, script tags, emphasis markers, `\$`).
constexpr int markup_zone = -1;

/// Shared renderer. Readable mode also writes validated math, emphasis pairs,
/// and converted script tags; literal mode escapes them as text. `links`
/// (sorted, nonoverlapping, in plain prose) are written in place of their text.
/// `zones`, when given, receives the classification above for each byte.
std::string render_inline(const std::string_view source, const bool readable,
                          const std::vector<PlannedLink>* links = nullptr,
                          std::vector<int>* zones = nullptr) {
  const auto text = inline_text(source);
  std::string output;
  output.reserve(text.size() + text.size() / 8U);
  if (zones != nullptr) {
    zones->assign(text.size(), 0);
  }
  const auto mark = [&](const std::size_t begin, const std::size_t end, const int zone) {
    if (zones != nullptr) {
      std::fill(zones->begin() + static_cast<std::ptrdiff_t>(begin),
                zones->begin() + static_cast<std::ptrdiff_t>(end), zone);
    }
  };
  std::size_t next_link = 0;
  // Writes the link that starts at `index`, if any, and returns its end.
  const auto link_at = [&](const std::size_t index) -> std::size_t {
    if (links == nullptr || next_link >= links->size() || (*links)[next_link].begin != index) {
      return 0U;
    }
    output += (*links)[next_link].markdown;
    return (*links)[next_link++].end;
  };
  PlainEscaper plain(text);
  int emphasis_pairs = 0;
  for (std::size_t index = 0; index < text.size();) {
    if (const auto end = link_at(index); end > 0U) {
      index = end;
      continue;
    }
    const auto character = text[index];
    if (readable && character == '\\' && at(text, index + 1U) == '$') {
      output += "\\$";  // The model's spelling of a literal dollar sign.
      mark(index, index + 2U, markup_zone);
      index += 2U;
      continue;
    }
    if (readable && character == '$') {
      if (const auto length = math_span_length(text, index); length > 0U) {
        const auto span = text.substr(index, length);
        check_math(span.substr(1U, length - 2U));
        output.append(span);
        mark(index, index + length, markup_zone);
        index += length;
        continue;
      }
    }
    if (readable && character == '*') {
      if (const auto length = emphasis_length(text, index); length > 0U) {
        const auto run = text[index + 1U] == '*' ? 2U : 1U;
        mark(index, index + run, markup_zone);
        mark(index + run, index + length - run, ++emphasis_pairs);
        mark(index + length - run, index + length, markup_zone);
        output.append(run, '*');
        for (auto inner = index + run; inner < index + length - run;) {
          const auto end = link_at(inner);
          inner = end > 0U ? end : plain.append(output, inner);
        }
        output.append(run, '*');
        index += length;
        continue;
      }
    }
    if (readable && character == '<') {
      std::string math;
      if (const auto length = script_tag_length(text, index, math); length > 0U) {
        output += math;
        mark(index, index + length, markup_zone);
        index += length;
        continue;
      }
    }
    index = plain.append(output, index);
  }
  return output;
}

/// Characters that may sit directly before or after a linked mention without
/// changing how the neighbouring Markdown is read. A `*` is either an emphasis
/// marker around the link or a literal that PlainEscaper escapes.
bool link_boundary(const std::string_view text, const std::size_t begin, const std::size_t end) {
  constexpr std::string_view opening = " (*\"'";
  constexpr std::string_view closing = " .,;:!?)*\"'";
  const auto before_text = text.substr(0, begin);
  const auto after_text = text.substr(end);
  const bool before_ok = before_text.empty() || opening.contains(before_text.back()) ||
                         before_text.ends_with("\u201c") || before_text.ends_with("\u2018");
  const bool after_ok = after_text.empty() || closing.contains(after_text.front()) ||
                        after_text.starts_with("\u201d") || after_text.starts_with("\u2019");
  return before_ok && after_ok;
}

/// Display text is written inside `[[...|...]]` unescaped, so it may hold only
/// the title's words and harmless separators.
bool plain_display_text(const std::string_view shown) {
  return std::ranges::all_of(shown, [](const char character) {
    const auto byte = static_cast<unsigned char>(character);
    return byte >= 0x80U || ascii_alnum(character) ||
           std::string_view(" '-.,()/+").contains(character);
  });
}

void check_text(ValidationResult& result, const std::string& path,
                const std::string_view text, const bool single_line,
                const bool allow_empty = false, const bool inline_markup = false) {
  try {
    const auto flattened = inline_text(text);
    if (!allow_empty && flattened.empty()) {
      result.issues.push_back({path, "must contain visible text"});
    }
    if (single_line && text.find_first_of("\r\n\t") != std::string_view::npos) {
      result.issues.push_back({path, "must be a single line"});
    }
    if (single_line && (text.find("\u2028") != std::string_view::npos ||
                        text.find("\u2029") != std::string_view::npos)) {
      result.issues.push_back({path, "must be a single line"});
    }
    if (text.find("kc:managed:") != std::string_view::npos) {
      result.issues.push_back({path, "must not contain a reserved ownership marker"});
    }
    if (inline_markup) {
      static_cast<void>(render_inline(text, true));  // Rejects unsafe math.
    }
  } catch (const std::invalid_argument& error) {
    result.issues.push_back({path, error.what()});
  }
}

void check_citations(ValidationResult& result, const std::string& path,
                     const std::vector<Citation>& citations) {
  for (std::size_t index = 0; index < citations.size(); ++index) {
    check_text(result, path + "/" + std::to_string(index) + "/quote",
               citations[index].quote, false);
  }
}

}  // namespace

ValidationResult validate_plain_text(const std::string_view text,
                                     const bool single_line,
                                     const bool allow_empty) {
  ValidationResult result;
  check_text(result, "", text, single_line, allow_empty);
  return result;
}

ValidationResult validate_markdown(const ArticleProposal& proposal) {
  ValidationResult result;
  check_text(result, "/article/title", proposal.article.title, true);
  for (std::size_t index = 0; index < proposal.article.aliases.size(); ++index) {
    check_text(result, "/article/aliases/" + std::to_string(index),
               proposal.article.aliases[index], true);
  }
  for (std::size_t index = 0; index < proposal.sections.size(); ++index) {
    const auto& section = proposal.sections[index];
    const auto path = "/sections/" + std::to_string(index);
    check_text(result, path + "/heading", section.heading, true, false, true);
    for (std::size_t block_index = 0; block_index < section.blocks.size(); ++block_index) {
      const auto& block = section.blocks[block_index];
      const auto block_path = path + "/blocks/" + std::to_string(block_index);
      check_text(result, block_path + "/text", block.text, false, false, true);
      check_citations(result, block_path + "/citations", block.citations);
    }
  }
  for (std::size_t index = 0; index < proposal.related_concepts.size(); ++index) {
    const auto& related = proposal.related_concepts[index];
    const auto path = "/related_concepts/" + std::to_string(index);
    check_text(result, path + "/title", related.title, true);
    check_text(result, path + "/reason", related.reason, false, true, true);
    // Wiki-link destinations cannot safely express these separators. Refuse
    // them before review instead of silently linking a different page/heading.
    if (related.title.find_first_of("[]#|^") != std::string::npos) {
      result.issues.push_back({path + "/title", "must be an unambiguous wiki-link destination (no []#|^)"});
    }
    try {
      static_cast<void>(concept_filename(related.title));
    } catch (const std::invalid_argument& error) {
      result.issues.push_back({path + "/title", error.what()});
    }
    check_citations(result, path + "/citations", related.citations);
  }
  return result;
}

std::string markdown_literal(const std::string_view text) {
  return render_inline(text, false);
}

std::string markdown_inline(const std::string_view text) {
  return render_inline(text, true);
}

LinkedMarkdown markdown_inline_linked(const std::string_view text,
                                      const std::vector<std::string>& titles) {
  const auto folded = inline_text(text);
  std::vector<int> zones;
  static_cast<void>(render_inline(folded, true, nullptr, &zones));
  // Words that PlainEscaper treats as URLs or email addresses stay whole.
  for (std::size_t start = 0; start < folded.size();) {
    const auto space = folded.find(' ', start);
    const auto end = space == std::string::npos ? folded.size() : space;
    const auto word = std::string_view(folded).substr(start, end - start);
    if (word.find("://") != std::string_view::npos || word.find('@') != std::string_view::npos ||
        std::ranges::any_of(std::views::iota(std::size_t{0}, word.size()), [&](const auto index) {
          return starts_with_ignoring_case(word, index, "www.");
        })) {
      std::fill(zones.begin() + static_cast<std::ptrdiff_t>(start),
                zones.begin() + static_cast<std::ptrdiff_t>(end), markup_zone);
    }
    start = end + 1U;
  }

  LinkedMarkdown result;
  std::vector<PlannedLink> links;
  for (std::size_t title_index = 0; title_index < titles.size(); ++title_index) {
    const auto& title = titles[title_index];
    for (std::size_t from = 0; from < folded.size();) {
      auto span = find_lexical_phrase(std::string_view(folded).substr(from), title);
      if (!span) {
        break;
      }
      const auto begin = span->begin + from;
      const auto end = span->end + from;
      from = end;
      const auto zone = zones[begin];
      const bool one_zone =
          zone != markup_zone &&
          std::all_of(zones.begin() + static_cast<std::ptrdiff_t>(begin),
                      zones.begin() + static_cast<std::ptrdiff_t>(end),
                      [&](const int other) { return other == zone; });
      const bool overlaps = std::ranges::any_of(links, [&](const PlannedLink& link) {
        return begin < link.end && link.begin < end;
      });
      const auto shown = std::string_view(folded).substr(begin, end - begin);
      if (!one_zone || overlaps || !link_boundary(folded, begin, end) ||
          !plain_display_text(shown)) {
        continue;
      }
      links.push_back({begin, end,
                       "[[" + (shown == title ? title : title + "|" + std::string(shown)) + "]]"});
      result.linked.push_back(title_index);
      break;
    }
  }
  std::ranges::sort(links, {}, &PlannedLink::begin);
  std::ranges::sort(result.linked);
  result.markdown = render_inline(folded, true, &links);
  return result;
}

std::string searchable_text(const std::string_view article) {
  static const std::regex footnote_definition(R"(^ {0,3}\[\^[^\]]+\]:.*$)");
  // Links and references start at an unescaped "[", so escaped literal text
  // such as \[^note\] keeps its words.
  static const std::regex footnote_reference(R"((^|[^\\])\[\^[^\]\s\\]+\])");
  static const std::regex block_marker(R"(^ {0,3}(#{1,6} |[-*+] |>+ ?|[0-9]{1,9}[.)] ))");
  static const std::regex wiki_link(R"((^|[^\\])!?\[\[([^\]|]*\|)?([^\]]*)\]\])");
  static const std::regex markdown_link(R"((^|[^\\])!?\[((?:[^\]\\]|\\.)*)\]\([^)]*\))");

  std::string_view rest = article;
  // Frontmatter is metadata, not body text; title and aliases are indexed
  // in their own columns.
  if (rest.starts_with("---\n") || rest.starts_with("---\r\n")) {
    const auto close = rest.find("\n---", 3U);
    if (close != std::string_view::npos) {
      const auto line_end = rest.find('\n', close + 4U);
      rest = line_end == std::string_view::npos ? std::string_view{} : rest.substr(line_end + 1U);
    }
  }

  std::string output;
  bool in_comment = false;
  for (std::size_t start = 0; start < rest.size();) {
    const auto newline = rest.find('\n', start);
    const auto end = newline == std::string_view::npos ? rest.size() : newline;
    std::string line(rest.substr(start, end - start));
    start = newline == std::string_view::npos ? rest.size() : newline + 1U;

    // Drop HTML comments, including the writer's ownership markers.
    std::string visible;
    for (std::size_t index = 0; index < line.size();) {
      if (in_comment) {
        const auto close = line.find("-->", index);
        if (close == std::string::npos) {
          index = line.size();
        } else {
          in_comment = false;
          index = close + 3U;
        }
      } else {
        const auto open = line.find("<!--", index);
        visible.append(line, index, open == std::string::npos ? std::string::npos : open - index);
        if (open == std::string::npos) {
          index = line.size();
        } else {
          in_comment = true;
          index = open + 4U;
        }
      }
    }
    if (std::regex_match(visible, footnote_definition)) {
      continue;
    }
    visible = std::regex_replace(visible, block_marker, "");
    visible = std::regex_replace(visible, footnote_reference, "$1");
    visible = std::regex_replace(visible, wiki_link, "$1$3");
    visible = std::regex_replace(visible, markdown_link, "$1$2");

    // Remove escape backslashes and emphasis markers; keep math as written.
    std::string plain;
    for (std::size_t index = 0; index < visible.size(); ++index) {
      const auto character = visible[index];
      const auto next = at(visible, index + 1U);
      if (character == '\\' && next != '\0' && std::ispunct(static_cast<unsigned char>(next)) != 0 &&
          next != '\\') {
        plain.push_back(next);
        ++index;
      } else if (character == ' ' && plain.ends_with(' ')) {
        continue;  // A removed reference can leave two spaces.
      } else if (character != '*' && character != '\r') {
        plain.push_back(character);
      }
    }
    const auto first = plain.find_first_not_of(' ');
    if (first == std::string::npos) {
      continue;
    }
    if (!output.empty()) {
      output.push_back(' ');
    }
    output.append(plain, first, plain.find_last_not_of(' ') - first + 1U);
  }
  return output;
}

bool safe_managed_section_id(const std::string_view id) {
  return !id.empty() && id.size() <= 128U &&
      std::ranges::all_of(id, [](const char character) {
        return (character >= 'a' && character <= 'z') ||
               (character >= 'A' && character <= 'Z') ||
               (character >= '0' && character <= '9') ||
               character == '-' || character == '_' || character == '.';
      });
}

}  // namespace kc::domain
