// Benchmark adapter for `kc review extraction --suggest-dir`: print the
// suggestion for one image, using the same Vision draft, prompt, and model
// settings as production. The formula benchmark runs it once per crop.
#include "kc/extraction/adapters.hpp"
#include "kc/models/ollama_language_model.hpp"
#include "kc/models/page_transcription.hpp"

#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>

int main(const int argc, char** argv) {
  if (argc != 3) {
    std::cerr << "usage: formula_page_model MODEL IMAGE\n";
    return 2;
  }
  try {
    std::ifstream input(argv[2], std::ios::binary);
    std::string image{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    if (image.empty()) throw std::runtime_error("could not read image");
    // A page Vision cannot read has an empty draft in production as well.
    const auto vision = kc::extraction::make_handwriting_ocr_provider("eng");
    const auto draft = vision ? vision->recognize(argv[2]).text : std::string{};
    kc::domain::OllamaConfig config;
    config.model = argv[1];
    kc::models::OllamaLanguageModel model(config);
    std::cout << kc::models::transcribe_page(model, std::move(image), draft);
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
