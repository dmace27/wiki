#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace kc::extraction {

/// Failure reported by a concrete PDF or OCR integration.
class AdapterError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

/// One page image produced by a PDF renderer.
struct RenderedPage {
  std::uint32_t page_number{1};
  std::filesystem::path image_path;
};

/// Result from a local OCR provider.
struct OcrResult {
  bool succeeded{false};
  std::string text;
  /// Safe diagnostic text suitable for the local extraction run record.
  std::string error_message;
};

/// Status a command runner returns when it stopped a program that ran longer
/// than its time limit. Real exit statuses are never negative.
inline constexpr int command_timed_out_status = -1;

/// Time limit for one per-page child process (`pdftotext`, `tesseract`).
inline constexpr std::chrono::seconds default_page_command_timeout{120};

/// Time limit for `pdftoppm`, which renders every page of a PDF in one run.
inline constexpr std::chrono::seconds default_render_command_timeout{1800};

/// Executes one local program without passing arguments through a shell.
///
/// Keeping process execution injectable lets adapter behavior be tested
/// without requiring Poppler or Tesseract in the unit-test environment.
class CommandRunner {
 public:
  virtual ~CommandRunner() = default;
  /// Run until the program exits, with no time limit.
  [[nodiscard]] virtual int run(
      std::string_view executable,
      const std::vector<std::string>& arguments) = 0;

  /// Run with a time limit. A runner that stops the program at the limit
  /// returns `command_timed_out_status`. The default ignores the limit, which
  /// suits test doubles that never block.
  [[nodiscard]] virtual int run_with_timeout(
      std::string_view executable,
      const std::vector<std::string>& arguments,
      [[maybe_unused]] std::chrono::seconds timeout) {
    return run(executable, arguments);
  }
};

/// Production command runner backed by direct OS process creation.
class LocalCommandRunner final : public CommandRunner {
 public:
  [[nodiscard]] int run(
      std::string_view executable,
      const std::vector<std::string>& arguments) override;

  /// On POSIX systems the program is killed with SIGKILL once `timeout`
  /// passes, and the call returns `command_timed_out_status`. A zero timeout
  /// means no limit. Windows builds do not enforce the limit.
  [[nodiscard]] int run_with_timeout(
      std::string_view executable,
      const std::vector<std::string>& arguments,
      std::chrono::seconds timeout) override;
};

/// Time limits for the Poppler programs. A stuck `pdftoppm` fails the whole
/// extraction with an error; a stuck `pdftotext` makes that page use OCR.
struct PopplerTimeouts {
  std::chrono::seconds render{default_render_command_timeout};
  std::chrono::seconds page_text{default_page_command_timeout};
};

/// Pluggable PDF text and rendering boundary.
class PdfAdapter {
 public:
  virtual ~PdfAdapter() = default;

  [[nodiscard]] virtual std::string_view name() const noexcept = 0;

  /// Render every PDF page into `output_directory`.
  [[nodiscard]] virtual std::vector<RenderedPage> render_pages(
      const std::filesystem::path& pdf_path,
      const std::filesystem::path& output_directory) = 0;

  /// Return page-local native text. `nullopt` means native extraction failed;
  /// an empty string means extraction ran but found no text.
  [[nodiscard]] virtual std::optional<std::string> extract_native_text(
      const std::filesystem::path& pdf_path,
      std::uint32_t page_number,
      const std::filesystem::path& working_directory) = 0;
};

/// Pluggable local OCR boundary.
class OcrProvider {
 public:
  virtual ~OcrProvider() = default;
  [[nodiscard]] virtual std::string_view name() const noexcept = 0;
  [[nodiscard]] virtual OcrResult recognize(
      const std::filesystem::path& image_path) = 0;
};

/// Poppler command-line adapter using `pdftoppm` and `pdftotext`.
class PopplerPdfAdapter final : public PdfAdapter {
 public:
  explicit PopplerPdfAdapter(
      std::shared_ptr<CommandRunner> command_runner =
          std::make_shared<LocalCommandRunner>(),
      std::string renderer_executable = "pdftoppm",
      std::string text_executable = "pdftotext",
      PopplerTimeouts timeouts = {});

  [[nodiscard]] std::string_view name() const noexcept override;
  [[nodiscard]] std::vector<RenderedPage> render_pages(
      const std::filesystem::path& pdf_path,
      const std::filesystem::path& output_directory) override;
  [[nodiscard]] std::optional<std::string> extract_native_text(
      const std::filesystem::path& pdf_path,
      std::uint32_t page_number,
      const std::filesystem::path& working_directory) override;

 private:
  std::shared_ptr<CommandRunner> command_runner_;
  std::string renderer_executable_;
  std::string text_executable_;
  PopplerTimeouts timeouts_;
};

/// Local typed-document OCR adapter using the Tesseract command-line program.
/// A run longer than `timeout` fails that page with a timeout message.
class TesseractOcrProvider final : public OcrProvider {
 public:
  explicit TesseractOcrProvider(
      std::string language,
      std::shared_ptr<CommandRunner> command_runner =
          std::make_shared<LocalCommandRunner>(),
      std::string executable = "tesseract",
      std::chrono::seconds timeout = default_page_command_timeout);

  [[nodiscard]] std::string_view name() const noexcept override;
  [[nodiscard]] OcrResult recognize(
      const std::filesystem::path& image_path) override;

 private:
  std::string language_;
  std::shared_ptr<CommandRunner> command_runner_;
  std::string executable_;
  std::chrono::seconds timeout_;
};

/// Select one explicitly configured local engine. Unavailable and unknown
/// providers report configuration errors instead of falling back.
[[nodiscard]] std::unique_ptr<OcrProvider> make_local_ocr_provider(
    std::string_view provider, const std::string& language);

/// Create the engine used for sources marked as handwriting. Return null where
/// none is available, so callers report that instead of using a weaker engine.
[[nodiscard]] std::unique_ptr<OcrProvider> make_handwriting_ocr_provider(
    const std::string& language);

}  // namespace kc::extraction
