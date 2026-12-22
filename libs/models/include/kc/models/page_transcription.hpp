#pragma once

#include "kc/domain/types.hpp"
#include "kc/models/language_model.hpp"

#include <string>
#include <string_view>

namespace kc::models {

/// Recorded with each suggestion so output from different prompts can be told
/// apart. Change it whenever the prompt in `page_transcription.cpp` changes.
inline constexpr std::string_view page_transcription_prompt_version = "page-transcription-v1";

/// Local vision model used for suggestions when `kc.json` names none. Projects
/// set `providers.llm.ollama.vision_model` to choose another.
inline constexpr std::string_view default_page_transcription_model =
    domain::default_ollama_vision_model;

/// Suggest a transcription of one handwritten page from its PNG bytes.
///
/// `ocr_draft` may be empty; otherwise it is passed as a hint, because it helps
/// the model keep wording it would "correct" from the image alone. The result
/// is untrusted, and empty for a blank page. Throws `ModelAdapterError` when
/// the provider fails or its reply is cut off.
[[nodiscard]] std::string transcribe_page(LanguageModel& model, std::string image_png,
                                          std::string_view ocr_draft);

}  // namespace kc::models
