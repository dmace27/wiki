#pragma once

#include "kc/domain/types.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace kc::domain {

/// Shared visible UTF-8 text/ownership-marker check. Issue paths are relative
/// to the text itself so callers can prepend their actual contract field.
[[nodiscard]] ValidationResult validate_plain_text(
    std::string_view text, bool single_line, bool allow_empty = false);

/// Validate text that the compiler will place into Markdown. Used by parsing,
/// generation, review, approval, and apply rather than deferred until writing.
[[nodiscard]] ValidationResult validate_markdown(const ArticleProposal& proposal);

/// Render untrusted UTF-8 as literal inline Markdown. Line breaks and horizontal
/// whitespace are folded to spaces. A character is backslash escaped only where
/// it could start Markdown or Obsidian syntax, so ordinary punctuation stays
/// readable while text cannot introduce headings, lists, links, wiki links,
/// embeds, HTML, footnotes, code, tags, or math. Throws for unsafe Unicode.
[[nodiscard]] std::string markdown_literal(std::string_view text);

/// Like markdown_literal, but also writes the inline markup the proposal text
/// contract allows: `$...$` LaTeX math (validated and written unescaped),
/// `*emphasis*` and `**strong**` pairs, and `<sup>`/`<sub>` tags with short
/// plain content, which become `$^{...}$`/`$_{...}$`. `\$` is a literal dollar
/// sign, and a `$` that does not pair renders literally. Throws
/// std::invalid_argument for unsafe Unicode or math that could emit links,
/// HTML, resource requests, or macro definitions.
[[nodiscard]] std::string markdown_inline(std::string_view text);

/// markdown_inline output with wiki links, plus which titles were linked.
struct LinkedMarkdown {
  std::string markdown;
  /// Indices into the `titles` argument that received a link, ascending.
  std::vector<std::size_t> linked;
};

/// Render `text` like markdown_inline and turn the first suitable mention of
/// each title into `[[Title]]`, or `[[Title|shown text]]` when the wording
/// differs. Mentions are found with find_lexical_phrase, so case and
/// punctuation between words do not matter. A mention is suitable only in
/// plain prose: never inside math, a converted script tag, an emphasis marker,
/// or a URL-like word, never across an emphasis boundary, and only between
/// spaces, brackets, quotes, or sentence punctuation. Titles are tried in the
/// given order and links never overlap, so callers pass longer titles first.
/// Without links the output equals markdown_inline(text). Throws like
/// markdown_inline.
[[nodiscard]] LinkedMarkdown markdown_inline_linked(std::string_view text,
                                                    const std::vector<std::string>& titles);

/// Readable text of a Markdown article for the search index: no frontmatter,
/// HTML comments, footnote references or definitions, block markers, link
/// targets, or escape backslashes. Lines are joined with single spaces.
[[nodiscard]] std::string searchable_text(std::string_view article);

/// Section IDs are inserted in an HTML comment attribute, never as model text.
[[nodiscard]] bool safe_managed_section_id(std::string_view id);

}  // namespace kc::domain
