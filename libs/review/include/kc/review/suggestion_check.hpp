#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace kc::review {

/// One suggestion line that disagrees with the OCR draft. It is a reason to
/// look at the page, not proof of an error.
struct SuggestionFlag {
  std::size_t line{1};                 ///< One-based line in the suggestion.
  std::vector<std::string> unmatched;  ///< Digits and signs missing from the draft.
  std::vector<std::string> swapped;    ///< Pairs such as `A_2|A_1` OCR read in the other order.
  std::vector<std::string> words;      ///< Words OCR read nothing like there.
  std::vector<std::string> missing;    ///< OCR lines after this one that the suggestion lacks.
  std::vector<std::string> draft_lines;  ///< What OCR read there; may be empty, and ends in "…" if cut off.
};

/// Parts of a page that had too much text to compare. Without this, a page that
/// was not checked would look like a page without problems.
struct UncheckedParts {
  bool page{false};                ///< Nothing was compared, so there are no flags.
  std::vector<std::size_t> lines;  ///< One-based suggestion lines, in order, compared only
                                   ///< for digits and signs, not for order and words.
  std::size_t draft_lines{0};      ///< OCR lines not looked for in the suggestion.

  [[nodiscard]] bool empty() const { return !page && lines.empty() && draft_lines == 0U; }
};

/// Everything `check_suggestion` found, and what it could not check.
struct SuggestionCheck {
  std::vector<SuggestionFlag> flags;
  UncheckedParts unchecked;
};

/// Compare a model's suggestion with the independent OCR draft of the same page.
///
/// The model writes fluent text even where it changes what the author wrote,
/// while OCR garbles handwriting in predictable ways. A line is flagged when:
///
/// - it has a digit or comparison sign the draft lacks there, since OCR rarely
///   invents a number;
/// - two symbols around a separator whose order matters, such as `|` or `-`,
///   fit what OCR read better in the other order (`P(A_2|A_1)` for `P(A_1|A_2)`);
/// - a prose word of four or more letters matches nothing OCR read there;
/// - an OCR line of several words has almost none of them in the suggestion
///   nearby, so the model may have left it out.
///
/// Small changes to words and symbols, garbled lines OCR misses entirely, and a
/// wrong `1` (which OCR loses too often to be a signal) are not detected.
///
/// Time and memory are bounded for texts of any size. Far beyond the size of a
/// real page, the costliest checks are left out first and then the whole
/// comparison; `unchecked` says which.
[[nodiscard]] SuggestionCheck check_suggestion(std::string_view draft, std::string_view suggestion);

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
  UncheckedParts unchecked;
};

/// Render page images beside their suggestions, with flagged lines highlighted,
/// as one self-contained HTML document without scripts or network requests.
[[nodiscard]] std::string render_suggestion_review(const std::vector<SuggestionReviewPage>& pages);

}  // namespace kc::review
