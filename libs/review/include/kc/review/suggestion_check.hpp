#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace kc::review {

/// One suggestion line whose numbers or comparison signs the OCR draft does not
/// support. It is a reason to look at the page, not proof of an error.
struct SuggestionFlag {
  std::size_t line{1};                 ///< One-based line in the suggestion.
  std::vector<std::string> unmatched;  ///< Digits and signs missing from the draft.
  std::vector<std::string> draft_lines;  ///< What OCR read there; may be empty.
};

/// Compare a model's suggestion with the independent OCR draft of the same page.
///
/// The model writes fluent text even where it changes what the author wrote,
/// while OCR garbles words but rarely invents a digit. A digit or comparison
/// sign that only the suggestion has is therefore worth checking.
///
/// Changed words, letters, and other symbols, omitted lines, and a wrong `1`
/// (which OCR loses too often to be a signal) are not detected.
[[nodiscard]] std::vector<SuggestionFlag> check_suggestion(std::string_view draft,
                                                           std::string_view suggestion);

/// Whether a suggestion has any text besides `[illegible]` markers, which the
/// model writes where it could read nothing. Without any, there is nothing to
/// accept as the page's reviewed text.
[[nodiscard]] bool has_readable_text(std::string_view suggestion);

/// One page of the side-by-side review document.
struct SuggestionReviewPage {
  std::uint32_t page_number{1};
  std::string image_file;  ///< File name relative to the document.
  std::string suggestion;
  bool draft_is_blank{false};  ///< OCR read nothing, so flags mean little.
  std::vector<SuggestionFlag> flags;
};

/// Render page images beside their suggestions, with flagged lines highlighted,
/// as one self-contained HTML document without scripts or network requests.
[[nodiscard]] std::string render_suggestion_review(const std::vector<SuggestionReviewPage>& pages);

}  // namespace kc::review
