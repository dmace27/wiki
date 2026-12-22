#include "kc/models/page_transcription.hpp"

#include <utility>

namespace kc::models {
namespace {

// The model tends to repair the author's mistakes. Copying them matters more
// here than being right: the text becomes quotable evidence of what was written.
constexpr std::string_view system_prompt =
    "You transcribe one page of handwritten notes from its image.\n"
    "Copy only what is written on the page, in reading order, one line of text per written line.\n"
    "Keep the author's wording, abbreviations, numbers, and mistakes exactly. "
    "Never correct, solve, complete, explain, or summarize anything.\n"
    "Write mathematics as LaTeX between $ signs.\n"
    "Write [illegible] where you cannot read something.\n"
    "If the page has no writing, reply with nothing.\n"
    "Reply with the transcription only: no introduction, comments, or code fences.";

constexpr std::string_view whitespace = " \t\r\n";

std::string trimmed(const std::string_view text) {
  const auto first = text.find_first_not_of(whitespace);
  if (first == std::string_view::npos) return {};
  return std::string(text.substr(first, text.find_last_not_of(whitespace) - first + 1U));
}

/// Remove one code fence around the whole reply, which some models add anyway.
std::string without_code_fence(std::string text) {
  const auto first_line_end = text.find('\n');
  if (!text.starts_with("```") || !text.ends_with("```") ||
      first_line_end == std::string::npos || first_line_end + 3U > text.size()) {
    return text;
  }
  return trimmed(std::string_view(text).substr(first_line_end, text.size() - 3U - first_line_end));
}

}  // namespace

std::string transcribe_page(LanguageModel& model, std::string image_png,
                            const std::string_view ocr_draft) {
  std::string user_prompt = "Transcribe this page.";
  if (const auto draft = trimmed(ocr_draft); !draft.empty()) {
    user_prompt +=
        "\n\nA rough OCR draft with many errors follows. The image is authoritative.\n" + draft;
  }
  LanguageModelRequest request{.system_prompt = std::string(system_prompt),
                               .user_prompt = std::move(user_prompt)};
  request.images.push_back(std::move(image_png));
  // Ask for plain text, not JSON: models often leave LaTeX backslashes
  // unescaped, and a JSON parser then turns "\frac" into a form feed and "rac".
  auto text = without_code_fence(trimmed(model.generate(request).content));
  if (!text.empty()) text += '\n';
  return text;
}

}  // namespace kc::models
