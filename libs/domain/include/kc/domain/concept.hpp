#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace kc::domain {

/// NFC/full case folding of arbitrary UTF-8 text, without title validation.
[[nodiscard]] std::string fold_unicode_text(std::string_view text);

/// NFC display title with horizontal Unicode whitespace trimmed/collapsed.
/// Throws std::invalid_argument for malformed UTF-8 or nonportable filenames.
[[nodiscard]] std::string normalize_concept_title(std::string_view title);

/// Locale-independent NFC/full Unicode case folding; punctuation and accents
/// remain significant. Existing titles need not already be NFC to compare.
[[nodiscard]] std::string concept_identity_key(std::string_view title);

/// Stable ASCII slug. Punctuation collisions are rejected by the state layer.
[[nodiscard]] std::string canonical_concept_slug(std::string_view title);

/// UTF-8 title converted explicitly to the platform's native filename encoding.
[[nodiscard]] std::filesystem::path concept_filename(std::string_view title);

/// Check a recorded article filename without regenerating or renaming it.
void validate_concept_filename(const std::filesystem::path& path);

/// Unicode letters/numbers/marks and named programming symbols for lexical
/// matching. Invalid UTF-8 throws; punctuation-only input returns empty.
[[nodiscard]] std::string normalize_lexical_text(std::string_view text);

/// Byte span of a lexical phrase match inside original text.
struct TextSpan {
  std::size_t begin{0};
  std::size_t end{0};
};

/// Find the first place where `text` contains every lexical word of `phrase`
/// in order, compared as normalize_lexical_text compares them: case and
/// punctuation between words are ignored, and a match never starts or ends
/// inside a word. "Bayes’ rule" therefore matches "Bayes' Rule". The span
/// covers the original bytes from the first matched word to the last, so a
/// caller can replace exactly that text. A phrase with no words never matches.
/// Invalid UTF-8 throws std::invalid_argument.
[[nodiscard]] std::optional<TextSpan> find_lexical_phrase(std::string_view text,
                                                          std::string_view phrase);

}  // namespace kc::domain
