// Small benchmark driver for the same Vision adapter used by kc extract.
#include "kc/extraction/adapters.hpp"

#include <iostream>

namespace kc::extraction {
std::unique_ptr<OcrProvider> make_apple_vision_ocr_provider(std::string language);
}

int main(int argc, char* argv[]) {
  if (argc != 2) {
    std::cerr << "Usage: formula-vision IMAGE.png\n";
    return 2;
  }
  auto provider = kc::extraction::make_apple_vision_ocr_provider("eng");
  const auto result = provider->recognize(argv[1]);
  if (result.succeeded) {
    std::cout << result.text;
    return 0;
  }
  std::cerr << result.error_message << '\n';
  return result.error_message == "Apple Vision found no text" ? 3 : 1;
}
