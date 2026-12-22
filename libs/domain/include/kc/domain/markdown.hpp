#pragma once

#include "kc/domain/types.hpp"

#include <string>
#include <string_view>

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

/// Readable text of a Markdown article for the search index: no frontmatter,
/// HTML comments, footnote references or definitions, block markers, link
/// targets, or escape backslashes. Lines are joined with single spaces.
[[nodiscard]] std::string searchable_text(std::string_view article);

/// Section IDs are inserted in an HTML comment attribute, never as model text.
[[nodiscard]] bool safe_managed_section_id(std::string_view id);

}  // namespace kc::domain
