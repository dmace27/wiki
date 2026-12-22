#include "kc/extraction/adapters.hpp"
#include "../test_support.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

void write_file(const std::filesystem::path& path, const std::string& content) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << content;
}

class FixtureCommandRunner final : public kc::extraction::CommandRunner {
 public:
  [[nodiscard]] int run(
      const std::string_view executable,
      const std::vector<std::string>& arguments) override {
    commands.emplace_back(executable);
    if (executable == "fixture-renderer") {
      const auto prefix = std::filesystem::path(arguments.back());
      write_file(prefix.string() + "-1.png", "page one image");
      write_file(prefix.string() + "-2.png", "page two image");
      return 0;
    }
    if (executable == "fixture-text") {
      write_file(arguments.back(), "Native page text");
      return 0;
    }
    if (executable == "fixture-ocr") {
      auto output = std::filesystem::path(arguments.at(1));
      output += ".txt";
      write_file(output, "Locally recognized text");
      return 0;
    }
    return 127;
  }

  std::vector<std::string> commands;
};

}  // namespace

TEST_CASE("Poppler and Tesseract adapters use injectable local commands") {
  kc::test::TemporaryDirectory temporary;
  const auto pdf = temporary.path() / "fixture.pdf";
  const auto work = temporary.path() / "work";
  std::filesystem::create_directories(work);
  write_file(pdf, "%PDF fixture");
  auto runner = std::make_shared<FixtureCommandRunner>();

  kc::extraction::PopplerPdfAdapter poppler(
      runner, "fixture-renderer", "fixture-text");
  const auto pages = poppler.render_pages(pdf, work);
  REQUIRE(pages.size() == 2);
  CHECK(pages[0].page_number == 1);
  CHECK(pages[1].page_number == 2);
  const auto native = poppler.extract_native_text(pdf, 1, work);
  REQUIRE(native.has_value());
  CHECK(*native == "Native page text");

  kc::extraction::TesseractOcrProvider tesseract(
      "eng", runner, "fixture-ocr");
  const auto ocr = tesseract.recognize(pages[1].image_path);
  CHECK(ocr.succeeded);
  CHECK(ocr.text == "Locally recognized text");
  CHECK(runner->commands ==
        std::vector<std::string>{
            "fixture-renderer", "fixture-text", "fixture-ocr"});
}

TEST_CASE("local OCR selection uses the configured provider", "[ocr]") {
  using kc::extraction::AdapterError;
  using kc::extraction::make_local_ocr_provider;
  CHECK(make_local_ocr_provider("tesseract", "eng")->name() == "tesseract");
  CHECK_THROWS_AS(make_local_ocr_provider("remote-ocr", "eng"), AdapterError);
#if defined(__APPLE__)
  auto vision = make_local_ocr_provider("apple-vision", "kc-invalid-language");
  CHECK(vision->name() == "apple-vision");
  // Language validation fails before image recognition. No model run or
  // fixture-specific OS recognition accuracy is required by this test.
  const auto result = vision->recognize("unused.png");
  CHECK_FALSE(result.succeeded);
  CHECK(result.text.empty());
  CHECK_FALSE(result.error_message.empty());
#else
  CHECK_THROWS_AS(make_local_ocr_provider("apple-vision", "eng"), AdapterError);
#endif
}

namespace {

/// Records each time limit and reports every command as having timed out.
class TimingOutCommandRunner final : public kc::extraction::CommandRunner {
 public:
  [[nodiscard]] int run(const std::string_view, const std::vector<std::string>&) override {
    return 0;
  }
  [[nodiscard]] int run_with_timeout(const std::string_view executable,
                                     const std::vector<std::string>&,
                                     const std::chrono::seconds timeout) override {
    limits.emplace_back(std::string(executable), timeout);
    return kc::extraction::command_timed_out_status;
  }

  std::vector<std::pair<std::string, std::chrono::seconds>> limits;
};

}  // namespace

TEST_CASE("stuck Poppler and Tesseract commands fail with timeout errors", "[timeout]") {
  kc::test::TemporaryDirectory temporary;
  const auto pdf = temporary.path() / "fixture.pdf";
  const auto work = temporary.path() / "work";
  std::filesystem::create_directories(work);
  write_file(pdf, "%PDF fixture");
  auto runner = std::make_shared<TimingOutCommandRunner>();
  using std::chrono::seconds;

  kc::extraction::PopplerPdfAdapter poppler(
      runner, "fixture-renderer", "fixture-text",
      {.render = seconds{7}, .page_text = seconds{3}});
  try {
    static_cast<void>(poppler.render_pages(pdf, work));
    FAIL("rendering should time out");
  } catch (const kc::extraction::AdapterError& error) {
    CHECK(std::string(error.what()).find("pdftoppm) timed out after 7 s") != std::string::npos);
  }
  // A stuck text extractor yields no native text, so the page can use OCR.
  CHECK_FALSE(poppler.extract_native_text(pdf, 1, work).has_value());

  kc::extraction::TesseractOcrProvider tesseract("eng", runner, "fixture-ocr", seconds{5});
  const auto ocr = tesseract.recognize(work / "page-1.png");
  CHECK_FALSE(ocr.succeeded);
  CHECK(ocr.error_message == "Tesseract OCR timed out after 5 s");

  CHECK(runner->limits == std::vector<std::pair<std::string, seconds>>{
      {"fixture-renderer", seconds{7}}, {"fixture-text", seconds{3}}, {"fixture-ocr", seconds{5}}});

  // Production defaults bound every child process.
  kc::extraction::PopplerPdfAdapter defaults(runner, "r", "t");
  static_cast<void>(defaults.extract_native_text(pdf, 1, work));
  CHECK(runner->limits.back().second == kc::extraction::default_page_command_timeout);
}

#if !defined(_WIN32)
TEST_CASE("the local command runner kills a program at its time limit", "[timeout]") {
  kc::extraction::LocalCommandRunner runner;
  const auto started = std::chrono::steady_clock::now();
  CHECK(runner.run_with_timeout("sleep", {"30"}, std::chrono::seconds{1}) ==
        kc::extraction::command_timed_out_status);
  const auto elapsed = std::chrono::steady_clock::now() - started;
  CHECK(elapsed >= std::chrono::seconds{1});
  CHECK(elapsed < std::chrono::seconds{10});

  // Programs that finish in time keep their real exit status.
  CHECK(runner.run_with_timeout("sh", {"-c", "exit 3"}, std::chrono::seconds{10}) == 3);
  CHECK(runner.run_with_timeout("true", {}, std::chrono::seconds{10}) == 0);
  CHECK(runner.run("true", {}) == 0);
}
#endif
