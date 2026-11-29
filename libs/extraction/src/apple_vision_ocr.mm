#include "kc/extraction/adapters.hpp"

#import <Foundation/Foundation.h>
#import <Vision/Vision.h>

#include <utility>

namespace kc::extraction {
namespace {

/// Read a local PNG using the OS-bundled recognizer. Vision has no network
/// endpoint or model download step for this request.
class AppleVisionOcrProvider final : public OcrProvider {
 public:
  explicit AppleVisionOcrProvider(std::string language)
      : language_(language == "eng" ? "en-US" : std::move(language)) {}

  [[nodiscard]] std::string_view name() const noexcept override {
    return "apple-vision";
  }

  [[nodiscard]] OcrResult recognize(
      const std::filesystem::path& image_path) override {
    if (@available(macOS 13.0, *)) {
      @autoreleasepool {
        auto* request = [[VNRecognizeTextRequest alloc] init];
        request.revision = VNRecognizeTextRequestRevision3;
        request.recognitionLevel = VNRequestTextRecognitionLevelAccurate;
        // A prose dictionary can rewrite handwritten symbols and variables.
        request.usesLanguageCorrection = NO;
        auto* language = [[NSString alloc] initWithBytes:language_.data()
                                                  length:language_.size()
                                                encoding:NSUTF8StringEncoding];
        auto* supported = [request supportedRecognitionLanguagesAndReturnError:nullptr];
        if (supported == nil) {
          return {.error_message = "Apple Vision could not list recognition languages"};
        }
        if (language == nil || ![supported containsObject:language]) {
          return {.error_message = "Apple Vision does not support the configured language"};
        }
        request.recognitionLanguages = @[language];

        auto* url = [NSURL fileURLWithFileSystemRepresentation:image_path.c_str()
                                                  isDirectory:NO
                                                relativeToURL:nil];
        auto* handler = [[VNImageRequestHandler alloc] initWithURL:url options:@{}];
        NSError* error = nil;
        if (![handler performRequests:@[request] error:&error]) {
          // Framework errors can include local filenames.
          return {.error_message = "Apple Vision could not recognize the page image"};
        }

        std::string text;
        for (VNRecognizedTextObservation* observation in request.results) {
          auto* candidate = [observation topCandidates:1].firstObject;
          auto* bytes = [candidate.string dataUsingEncoding:NSUTF8StringEncoding];
          if (bytes.length == 0) continue;
          text.append(static_cast<const char*>(bytes.bytes), bytes.length);
          text.push_back('\n');
        }
        if (text.empty()) {
          return {.error_message = "Apple Vision found no text"};
        }
        return {.succeeded = true, .text = std::move(text)};
      }
    }
    return {.error_message = "Apple Vision OCR requires macOS 13 or later"};
  }

 private:
  std::string language_;
};

}  // namespace

std::unique_ptr<OcrProvider> make_apple_vision_ocr_provider(std::string language) {
  return std::make_unique<AppleVisionOcrProvider>(std::move(language));
}

}  // namespace kc::extraction
