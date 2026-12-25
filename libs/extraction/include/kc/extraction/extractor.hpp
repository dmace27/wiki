#pragma once

#include "kc/domain/types.hpp"
#include "kc/extraction/adapters.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace kc::extraction {

enum class ExtractionErrorKind {
  invalid_project,
  source_not_found,
  invalid_state,
  adapter_error,
  state_error,
};

class ExtractionError : public std::runtime_error {
 public:
  ExtractionError(ExtractionErrorKind kind, const std::string& message)
      : std::runtime_error(message), kind_(kind) {}

  [[nodiscard]] ExtractionErrorKind kind() const noexcept { return kind_; }

 private:
  ExtractionErrorKind kind_;
};

struct ExtractionResult {
  domain::SourceId source_id;
  domain::SourceVersionId source_version_id;
  domain::RunId run_id;
  std::vector<domain::ExtractedPage> pages;
  /// True when existing page rows were returned without re-running adapters.
  bool reused{false};
  /// Count of pages explicitly persisted with `text_status = failed`.
  std::size_t failed_pages{0};
  /// First failed page's safe diagnostic for a fresh extraction.
  std::string ocr_error;
  /// Pages rechecked by `retry_failed_pages`; zero for other extractions.
  std::size_t retried_pages{0};
};

/// Select an entire PDF or specific physical pages for mandatory review.
struct ExtractionReviewOverride {
  bool all_pages{false};
  std::vector<std::uint32_t> page_numbers;
};

/// Bypass embedded text on selected physical PDF pages, including on retries.
struct ExtractionOcrOverride {
  bool all_pages{false};
  std::vector<std::uint32_t> page_numbers;
};

/// Where a run is. Reported just before each page is read, and once more with
/// `page_number` 0 when every page is done.
struct ExtractionProgress {
  std::size_t done{0};
  std::size_t total{0};
  std::uint32_t page_number{0};
};

/// Converts the latest immutable version of a source into page-level state.
///
/// The default constructor selects Poppler and the configured local OCR
/// provider. The injectable constructor keeps the pipeline independent of
/// concrete rendering/OCR implementations.
class Extractor {
 public:
  explicit Extractor(std::filesystem::path project_root);
  /// `handwriting_provider` serves sources marked as handwriting. Without it,
  /// extracting such a source fails instead of using `ocr_provider`.
  Extractor(std::filesystem::path project_root,
            std::unique_ptr<PdfAdapter> pdf_adapter,
            std::unique_ptr<OcrProvider> ocr_provider,
            std::unique_ptr<OcrProvider> handwriting_provider = nullptr);

  /// Report progress of later PDF runs, for callers that show it. It has no
  /// effect on results. Rendering comes first, before the page count is known.
  void on_progress(std::function<void(const ExtractionProgress&)> observer) {
    progress_ = std::move(observer);
  }

  /// Extract the newest version for `source_id`.
  ///
  /// Existing current pages are returned unchanged unless `force` is true.
  /// Referenced pages/images remain immutable: forced extraction publishes new
  /// current identities with predecessor links instead of rewriting history.
  /// OCR failures still produce durable page rows with a failed status.
  /// Applying either override to existing pages requires a forced extraction.
  /// A source marked as handwriting always uses OCR and review on every page.
  [[nodiscard]] ExtractionResult extract(
      const domain::SourceId& source_id, bool force = false,
      const ExtractionReviewOverride& review_override = {},
      const ExtractionOcrOverride& ocr_override = {});

  /// Recheck only the pages of the newest version whose status is `failed`,
  /// using their existing images and the same decision as `extract`: a page OCR
  /// can now read becomes pending review, and one where OCR finds nothing
  /// becomes `blank` if its image is. Every other page, reviewed
  /// or not, keeps its text, status, and identity. This repairs pages that
  /// failed before blank pages had their own status, without `force`, which
  /// would discard reviews. Returns all current pages; with no failed page,
  /// nothing runs and `reused` is true.
  [[nodiscard]] ExtractionResult retry_failed_pages(const domain::SourceId& source_id);

 private:
  std::filesystem::path project_root_;
  domain::ProjectConfig config_;
  std::unique_ptr<PdfAdapter> pdf_adapter_;
  std::unique_ptr<OcrProvider> ocr_provider_;
  std::unique_ptr<OcrProvider> handwriting_provider_;
  std::function<void(const ExtractionProgress&)> progress_;
};

}  // namespace kc::extraction
