#include "kc/extraction/extractor.hpp"
#include "kc/extraction/blank_page.hpp"
#include "kc/compiler/compiler.hpp"
#include "kc/domain/id.hpp"
#include "kc/import/source_importer.hpp"
#include "kc/review/review_service.hpp"
#include "kc/storage/database.hpp"
#include "kc/storage/project_initializer.hpp"
#include "../page_image_fixture.hpp"
#include "../test_support.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

void write_file(const std::filesystem::path& path, const std::string& content) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << content;
}

kc::storage::InitOptions init_options(const std::filesystem::path& root) {
  return {
      .project_root = root,
      .vault_path = "vault",
      .migration_directory = KC_TEST_MIGRATIONS_DIR};
}

class FakePdfAdapter final : public kc::extraction::PdfAdapter {
 public:
  explicit FakePdfAdapter(std::vector<std::optional<std::string>> native_text)
      : native_text_(std::move(native_text)) {}

  [[nodiscard]] std::string_view name() const noexcept override {
    return "fake-poppler";
  }

  [[nodiscard]] std::vector<kc::extraction::RenderedPage> render_pages(
      const std::filesystem::path&,
      const std::filesystem::path& output_directory) override {
    ++render_calls;
    std::vector<kc::extraction::RenderedPage> pages;
    for (std::size_t index = 0; index < native_text_.size(); ++index) {
      const auto page_number = static_cast<std::uint32_t>(index + 1U);
      const auto image =
          output_directory / ("rendered-" + std::to_string(page_number) + ".png");
      write_file(image, "fake PNG page " + std::to_string(page_number));
      pages.push_back({page_number, image});
    }
    return pages;
  }

  [[nodiscard]] std::optional<std::string> extract_native_text(
      const std::filesystem::path&, const std::uint32_t page_number,
      const std::filesystem::path&) override {
    ++native_calls;
    return native_text_.at(static_cast<std::size_t>(page_number - 1U));
  }

  std::size_t render_calls{0};
  std::size_t native_calls{0};

 private:
  std::vector<std::optional<std::string>> native_text_;
};

class FakeOcrProvider final : public kc::extraction::OcrProvider {
 public:
  [[nodiscard]] std::string_view name() const noexcept override {
    return "fake-ocr";
  }

  [[nodiscard]] kc::extraction::OcrResult recognize(
      const std::filesystem::path& image_path) override {
    ++calls;
    if (image_path.filename() == "rendered-2.png") {
      return {.succeeded = true, .text = "Probability OCR recovered page two"};
    }
    if (image_path.filename() == "rendered-4.png") {
      return {.error_message = "fixture recognizer could not read page"};
    }
    if (image_path.filename() == "rendered-5.png") {
      return {.succeeded = true, .text = " \n\t"};
    }
    throw kc::extraction::AdapterError("intentional OCR test failure");
  }

  std::size_t calls{0};
};

class FailingPdfAdapter final : public kc::extraction::PdfAdapter {
 public:
  [[nodiscard]] std::string_view name() const noexcept override {
    return "failing-renderer";
  }

  [[nodiscard]] std::vector<kc::extraction::RenderedPage> render_pages(
      const std::filesystem::path& pdf_path,
      const std::filesystem::path&) override {
    throw kc::extraction::AdapterError(
        "intentional renderer failure: " + pdf_path.string());
  }

  [[nodiscard]] std::optional<std::string> extract_native_text(
      const std::filesystem::path&, std::uint32_t,
      const std::filesystem::path&) override {
    return std::nullopt;
  }
};

}  // namespace

TEST_CASE("Markdown and text imports each extract to one native logical page") {
  kc::test::TemporaryDirectory temporary;
  const auto project_root = temporary.path() / "project";
  const auto initialized =
      kc::storage::initialize_project(init_options(project_root));
  const auto markdown = temporary.path() / "probability.md";
  const auto text = temporary.path() / "notes.txt";
  write_file(markdown, "# Markov chains\nNative Markdown text.\n");
  write_file(text, "Native plain text.\n");

  kc::source_import::SourceImporter importer(project_root);
  const auto markdown_source = importer.import_file(markdown);
  const auto text_source = importer.import_file(text);

  auto pdf = std::make_unique<FakePdfAdapter>(
      std::vector<std::optional<std::string>>{});
  auto* pdf_observer = pdf.get();
  auto ocr = std::make_unique<FakeOcrProvider>();
  auto* ocr_observer = ocr.get();
  kc::extraction::Extractor extractor(
      project_root, std::move(pdf), std::move(ocr));

  const auto markdown_result =
      extractor.extract(markdown_source.source.source_id);
  const auto text_result = extractor.extract(text_source.source.source_id);

  REQUIRE(markdown_result.pages.size() == 1);
  CHECK(markdown_result.pages[0].page_number == 1);
  CHECK(markdown_result.pages[0].text ==
        "# Markov chains\nNative Markdown text.\n");
  CHECK(markdown_result.pages[0].text_status ==
        kc::domain::TextStatus::native);
  CHECK_FALSE(markdown_result.pages[0].image_path.has_value());
  REQUIRE(text_result.pages.size() == 1);
  CHECK(text_result.pages[0].text == "Native plain text.\n");
  CHECK(text_result.pages[0].text_status == kc::domain::TextStatus::native);
  CHECK(pdf_observer->render_calls == 0);
  CHECK(ocr_observer->calls == 0);

  kc::storage::Database database(initialized.state_path);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM source_pages") == 2);
  CHECK(database.scalar_integer(
            "SELECT COUNT(*) FROM extraction_runs WHERE status = 'completed'") ==
        2);
}

TEST_CASE("every PDF page is rendered and failed OCR remains explicitly failed") {
  kc::test::TemporaryDirectory temporary;
  const auto project_root = temporary.path() / "project";
  const auto initialized =
      kc::storage::initialize_project(init_options(project_root));
  const auto pdf_path = temporary.path() / "scanned-notes.pdf";
  write_file(pdf_path, "%PDF fake immutable fixture");

  kc::source_import::SourceImporter importer(project_root);
  const auto imported = importer.import_file(pdf_path);
  auto pdf = std::make_unique<FakePdfAdapter>(
      std::vector<std::optional<std::string>>{
          "Native Markov chain text", "", std::nullopt});
  auto* pdf_observer = pdf.get();
  auto ocr = std::make_unique<FakeOcrProvider>();
  auto* ocr_observer = ocr.get();
  kc::extraction::Extractor extractor(
      project_root, std::move(pdf), std::move(ocr));

  const auto result = extractor.extract(imported.source.source_id);

  REQUIRE(result.pages.size() == 3);
  CHECK(result.failed_pages == 1);
  CHECK(result.pages[0].page_number == 1);
  CHECK(result.pages[0].text_status == kc::domain::TextStatus::native);
  CHECK(result.pages[1].page_number == 2);
  CHECK(result.pages[1].text_status ==
        kc::domain::TextStatus::ocr_unreviewed);
  CHECK(result.pages[1].text == "Probability OCR recovered page two");
  CHECK(result.pages[2].page_number == 3);
  CHECK(result.pages[2].text_status == kc::domain::TextStatus::failed);
  CHECK(result.pages[2].text.empty());
  CHECK(pdf_observer->render_calls == 1);
  CHECK(pdf_observer->native_calls == 3);
  CHECK(ocr_observer->calls == 2);

  for (const auto& page : result.pages) {
    REQUIRE(page.image_path.has_value());
    CHECK_FALSE(page.image_path->is_absolute());
    CHECK(std::filesystem::is_regular_file(project_root / *page.image_path));
  }

  kc::storage::Database database(initialized.state_path);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM source_pages") == 3);
  CHECK(database.scalar_integer(
            "SELECT COUNT(*) FROM source_pages WHERE page_number BETWEEN 1 AND 3") ==
        3);
  CHECK(database.scalar_integer(
            "SELECT COUNT(*) FROM source_pages WHERE text_status = 'failed'") ==
        1);
  CHECK(database.scalar_integer(
            "SELECT COUNT(*) FROM source_pages "
            "WHERE image_path IS NULL OR substr(image_path, 1, 1) = '/'") ==
        0);
  CHECK(database.scalar_text(
            "SELECT status FROM extraction_runs ORDER BY rowid DESC LIMIT 1") ==
        "failed");
  CHECK(database.scalar_text(
            "SELECT error_message FROM extraction_runs "
            "ORDER BY rowid DESC LIMIT 1")
            .find(temporary.path().string()) == std::string::npos);
}

TEST_CASE("suspect native PDF text requires review alongside usable typeset pages",
          "[extraction-review]") {
  kc::test::TemporaryDirectory temporary;
  const auto project_root = temporary.path() / "project";
  static_cast<void>(kc::storage::initialize_project(init_options(project_root)));
  const auto pdf_path = temporary.path() / "mixed-notes.pdf";
  write_file(pdf_path, "%PDF fake immutable fixture");
  kc::source_import::SourceImporter importer(project_root);
  const auto source_id = importer.import_file(pdf_path).source.source_id;

  auto pdf = std::make_unique<FakePdfAdapter>(
      std::vector<std::optional<std::string>>{
          "Probability from a readable typeset page", "Probability P(A/B) F P(B) A)"});
  auto ocr = std::make_unique<FakeOcrProvider>();
  const auto* ocr_observer = ocr.get();
  kc::extraction::Extractor extractor(project_root, std::move(pdf), std::move(ocr));
  kc::compiler::Compiler compiler(project_root);
  const kc::compiler::CompileOptions options{
      .concept_title = "Probability", .source_ids = {source_id}};

  static_cast<void>(extractor.extract(source_id));
  REQUIRE(compiler.select_evidence(options).size() == 2);
  CHECK_THROWS_AS(extractor.extract(source_id, false, {.page_numbers = {2}}),
                  kc::extraction::ExtractionError);
  CHECK_THROWS_AS(extractor.extract(source_id, true, {.page_numbers = {3}}),
                  kc::extraction::ExtractionError);
  REQUIRE(compiler.select_evidence(options).size() == 2);

  static_cast<void>(extractor.extract(source_id, true, {.page_numbers = {2}}));
  const auto cached = extractor.extract(source_id);
  REQUIRE(cached.reused);
  REQUIRE(cached.pages.size() == 2);
  CHECK_FALSE(cached.pages[0].require_review);
  CHECK(cached.pages[1].require_review);
  CHECK(cached.pages[1].text_status == kc::domain::TextStatus::native);
  CHECK(cached.pages[1].extraction_method == kc::domain::ExtractionMethod::native);
  CHECK(ocr_observer->calls == 0);

  auto evidence = compiler.select_evidence(options);
  REQUIRE(evidence.size() == 1);
  CHECK(evidence.front().page_number == 1);

  kc::review::ReviewService reviewer(project_root);
  const auto pending = reviewer.review_extraction(source_id);
  REQUIRE(pending.pages.size() == 2);
  CHECK(kc::domain::needs_extraction_review(pending.pages[1].text_status,
                                           pending.pages[1].require_review));
  static_cast<void>(reviewer.correct_page_text(source_id, 2, "Probability P(A|B) differs from P(B|A)."));
  evidence = compiler.select_evidence(options);
  REQUIRE(evidence.size() == 2);
  const auto reviewed = reviewer.review_extraction(source_id);
  CHECK(reviewed.pages[1].text_status == kc::domain::TextStatus::reviewed);
  CHECK(reviewed.pages[1].extraction_method == kc::domain::ExtractionMethod::native);
  CHECK(reviewed.pages[1].text == "Probability P(A|B) differs from P(B|A).");

  static_cast<void>(extractor.extract(source_id, true));
  REQUIRE(compiler.select_evidence(options).size() == 1);
  static_cast<void>(extractor.extract(source_id, true, {.all_pages = true}));
  CHECK(compiler.select_evidence(options).empty());
  const auto before_accept = reviewer.review_extraction(source_id);
  static_cast<void>(reviewer.accept_page_text(source_id, 1));
  const auto after_accept = reviewer.review_extraction(source_id);
  REQUIRE(after_accept.pages.size() == 2);
  REQUIRE(before_accept.pages.size() == 2);
  CHECK(after_accept.pages[0].text == before_accept.pages[0].text);
  CHECK(after_accept.pages[0].text_status == kc::domain::TextStatus::reviewed);
  CHECK(after_accept.pages[0].extraction_method == kc::domain::ExtractionMethod::native);
  CHECK(after_accept.pages[1].text_status == kc::domain::TextStatus::native);
  evidence = compiler.select_evidence(options);
  REQUIRE(evidence.size() == 1);
  CHECK(evidence.front().page_number == 1);
}

TEST_CASE("explicit OCR bypasses suspect embedded text and retains review gates",
          "[ocr][extraction-review]") {
  using kc::domain::ExtractionMethod;
  using kc::domain::TextStatus;
  using kc::extraction::ExtractionError;
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  const auto pdf_path = temporary.path() / "mixed.pdf";
  write_file(pdf_path, "%PDF mixed fixture");
  kc::source_import::SourceImporter importer(root);
  const auto source = importer.import_file(pdf_path).source.source_id;
  auto pdf = std::make_unique<FakePdfAdapter>(
      std::vector<std::optional<std::string>>{
          "Probability textbook page", "Probability wrong operator",
          "Probability more textbook prose", "Probability wrong inequality",
          "Probability more dubious text"});
  auto* pdf_observer = pdf.get();
  kc::extraction::Extractor extractor(
      root, std::move(pdf), std::make_unique<FakeOcrProvider>());
  CHECK_THROWS_AS(extractor.extract(source, false, {}, {.page_numbers = {6}}),
                  ExtractionError);
  const auto result = extractor.extract(source, false, {}, {.page_numbers = {2, 4, 5}});
  REQUIRE(result.pages.size() == 5);
  CHECK(pdf_observer->native_calls == 2);
  CHECK(result.failed_pages == 2);
  CHECK(result.ocr_error == "Page 4 (fake-ocr): fixture recognizer could not read page");
  CHECK(result.pages[0].text_status == TextStatus::native);
  CHECK(result.pages[1].force_ocr);
  CHECK(result.pages[1].text_status == TextStatus::ocr_unreviewed);
  CHECK(result.pages[1].extraction_method == ExtractionMethod::ocr);
  for (const auto index : {3U, 4U}) {
    const auto& page = result.pages[index];
    CHECK(page.text_status == TextStatus::failed);
    CHECK(page.extraction_method == ExtractionMethod::ocr);
    CHECK(page.text.empty());
    REQUIRE(page.image_path);
    CHECK(std::filesystem::is_regular_file(root / *page.image_path));
  }
  kc::storage::Database database(initialized.state_path);
  CHECK(database.scalar_text(
            "SELECT ocr_provider FROM extraction_runs ORDER BY rowid DESC LIMIT 1") ==
        "fake-ocr");
  kc::compiler::Compiler compiler(root);
  const kc::compiler::CompileOptions options{
      .concept_title = "Probability", .source_ids = {source}};
  const auto before = compiler.select_evidence(options);
  REQUIRE(before.size() == 2);
  for (const auto& evidence : before) {
    CHECK((evidence.page_number == 1 || evidence.page_number == 3));
  }
  kc::review::ReviewService reviewer(root);
  CHECK_THROWS_AS(reviewer.accept_page_text(source, 4), kc::review::ReviewError);
  static_cast<void>(reviewer.accept_page_text(source, 2));
  static_cast<void>(reviewer.correct_page_text(source, 4, "Probability P(B) > 0"));
  const auto reviewed = reviewer.review_extraction(source);
  CHECK(reviewed.pages[1].extraction_method == ExtractionMethod::ocr);
  CHECK(reviewed.pages[3].extraction_method == ExtractionMethod::ocr);
  CHECK(reviewed.pages[3].image_path == result.pages[3].image_path);
  CHECK(compiler.select_evidence(options).size() == 4);

  CHECK_THROWS_AS(extractor.extract(source, false, {}, {.all_pages = true}),
                  ExtractionError);
  const auto retry = extractor.extract(source, true);
  CHECK(retry.pages[1].text_status == TextStatus::ocr_unreviewed);
  CHECK(retry.pages[3].text_status == TextStatus::failed);
  CHECK(pdf_observer->native_calls == 4);
  CHECK(compiler.select_evidence(options).size() == 2);
  const auto all = extractor.extract(source, true, {}, {.all_pages = true});
  CHECK(all.failed_pages == 4);
  CHECK(pdf_observer->native_calls == 4);
  CHECK(compiler.select_evidence(options).empty());
}

TEST_CASE("extraction is idempotent and force preserves stable page IDs") {
  kc::test::TemporaryDirectory temporary;
  const auto project_root = temporary.path() / "project";
  const auto initialized =
      kc::storage::initialize_project(init_options(project_root));
  const auto pdf_path = temporary.path() / "native.pdf";
  write_file(pdf_path, "%PDF fake immutable fixture");

  kc::source_import::SourceImporter importer(project_root);
  const auto imported = importer.import_file(pdf_path);
  auto pdf = std::make_unique<FakePdfAdapter>(
      std::vector<std::optional<std::string>>{"Usable native page text"});
  auto* pdf_observer = pdf.get();
  auto ocr = std::make_unique<FakeOcrProvider>();
  kc::extraction::Extractor extractor(
      project_root, std::move(pdf), std::move(ocr));

  const auto first = extractor.extract(imported.source.source_id);
  const auto repeated = extractor.extract(imported.source.source_id);
  const auto forced = extractor.extract(imported.source.source_id, true);

  REQUIRE(first.pages.size() == 1);
  REQUIRE(repeated.pages.size() == 1);
  REQUIRE(forced.pages.size() == 1);
  CHECK_FALSE(first.reused);
  CHECK(repeated.reused);
  CHECK_FALSE(forced.reused);
  CHECK(first.pages[0].page_id == repeated.pages[0].page_id);
  CHECK(first.pages[0].page_id == forced.pages[0].page_id);
  CHECK(pdf_observer->render_calls == 2);

  kc::storage::Database database(initialized.state_path);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM source_pages") == 1);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM extraction_runs") == 2);
}

TEST_CASE("forced extraction revisions retain cited pages and old images") {
  kc::test::TemporaryDirectory temporary;
  const auto project_root = temporary.path() / "project";
  const auto initialized =
      kc::storage::initialize_project(init_options(project_root));
  const auto pdf_path = temporary.path() / "cited-native.pdf";
  write_file(pdf_path, "%PDF fake immutable fixture");

  kc::source_import::SourceImporter importer(project_root);
  const auto imported = importer.import_file(pdf_path);
  auto pdf = std::make_unique<FakePdfAdapter>(
      std::vector<std::optional<std::string>>{"Usable native page text"});
  auto* pdf_observer = pdf.get();
  kc::extraction::Extractor extractor(
      project_root, std::move(pdf), std::make_unique<FakeOcrProvider>());
  const auto first = extractor.extract(imported.source.source_id);
  REQUIRE(first.pages.size() == 1U);

  kc::storage::Database database(initialized.state_path);
  const auto proposal_id = kc::domain::generate_proposal_id();
  database.execute(
      "INSERT INTO proposals(proposal_id, operation, payload_json, status, "
      "created_at) VALUES ('" +
      proposal_id.value +
      "', 'create_article', '{}', 'pending', '2026-08-11T12:00:00Z')");
  database.execute(
      "INSERT INTO proposal_citations(proposal_id, section_key, block_index, "
      "page_id, start_char, end_char, quote) VALUES ('" +
      proposal_id.value + "', 'working_explanation', 0, '" +
      first.pages.front().page_id.value + "', 0, 6, 'Usable')");

  const auto revision = extractor.extract(imported.source.source_id, true);
  REQUIRE(revision.pages.size() == 1U);
  CHECK(revision.pages.front().page_id != first.pages.front().page_id);
  CHECK(revision.pages.front().image_path != first.pages.front().image_path);
  CHECK(std::filesystem::exists(project_root / *first.pages.front().image_path));
  CHECK(pdf_observer->render_calls == 2U);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM source_pages") == 2);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM source_pages WHERE is_current = 1") == 1);
  CHECK(database.scalar_text("SELECT text FROM source_pages WHERE is_current = 0") == "Usable native page text");
  CHECK(database.scalar_text("SELECT supersedes_page_id FROM source_pages WHERE is_current = 1") == first.pages.front().page_id.value);
  CHECK(database.scalar_text("SELECT page_id FROM proposal_citations") == first.pages.front().page_id.value);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM extraction_runs") == 2);
}

TEST_CASE("fatal PDF rendering failures are recorded without fake page rows") {
  kc::test::TemporaryDirectory temporary;
  const auto project_root = temporary.path() / "project";
  const auto initialized =
      kc::storage::initialize_project(init_options(project_root));
  const auto pdf_path = temporary.path() / "broken.pdf";
  write_file(pdf_path, "%PDF invalid fixture");

  kc::source_import::SourceImporter importer(project_root);
  const auto imported = importer.import_file(pdf_path);
  kc::extraction::Extractor extractor(
      project_root, std::make_unique<FailingPdfAdapter>(),
      std::make_unique<FakeOcrProvider>());

  try {
    static_cast<void>(extractor.extract(imported.source.source_id));
    FAIL("expected renderer failure");
  } catch (const kc::extraction::ExtractionError& error) {
    CHECK(error.kind() == kc::extraction::ExtractionErrorKind::adapter_error);
  }

  kc::storage::Database database(initialized.state_path);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM source_pages") == 0);
  CHECK(database.scalar_text(
            "SELECT status FROM extraction_runs ORDER BY rowid DESC LIMIT 1") ==
        "failed");
  CHECK(database.scalar_text(
            "SELECT error_message FROM extraction_runs "
            "ORDER BY rowid DESC LIMIT 1")
            .find(temporary.path().string()) == std::string::npos);
}

TEST_CASE("handwritten sources use only handwriting OCR and hold every page", "[handwritten]") {
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  static_cast<void>(kc::storage::initialize_project(init_options(root)));
  const auto input = temporary.path() / "notes.pdf";
  write_file(input, "%PDF handwritten fixture");
  kc::source_import::SourceImporter importer(root);
  const auto imported = importer.import_file(input);
  const auto& source_id = imported.source.source_id;
  const std::vector<std::optional<std::string>> native{"P(A/B) F P(B) A)", "garbled native text"};

  // Extracted before the flag: the garbled embedded text is trusted.
  kc::extraction::Extractor plain(root, std::make_unique<FakePdfAdapter>(native),
                                  std::make_unique<FakeOcrProvider>());
  CHECK(plain.extract(source_id).pages[0].text_status == kc::domain::TextStatus::native);
  static_cast<void>(importer.import_file(input, {.source_id = source_id, .handwritten = true}));

  // Cached native pages are not reused, and a missing handwriting engine is an
  // error instead of a fallback to the configured one.
  const auto kind_of = [&](const bool force) {
    try {
      static_cast<void>(plain.extract(source_id, force));
    } catch (const kc::extraction::ExtractionError& error) {
      return error.kind();
    }
    FAIL("extraction should have been refused");
    return kc::extraction::ExtractionErrorKind::state_error;
  };
  CHECK(kind_of(false) == kc::extraction::ExtractionErrorKind::invalid_state);
  CHECK(kind_of(true) == kc::extraction::ExtractionErrorKind::adapter_error);

  auto pdf = std::make_unique<FakePdfAdapter>(native);
  auto configured = std::make_unique<FakeOcrProvider>();
  auto handwriting = std::make_unique<FakeOcrProvider>();
  const auto* pdf_view = pdf.get();
  const auto* configured_view = configured.get();
  const auto* handwriting_view = handwriting.get();
  kc::extraction::Extractor extractor(root, std::move(pdf), std::move(configured),
                                      std::move(handwriting));
  const auto result = extractor.extract(source_id, true);
  CHECK(pdf_view->native_calls == 0U);
  CHECK(configured_view->calls == 0U);
  CHECK(handwriting_view->calls == 2U);
  for (const auto& page : result.pages) {
    CHECK(page.force_ocr);
    CHECK(page.require_review);
    CHECK(page.text_status != kc::domain::TextStatus::native);
  }
  CHECK(extractor.extract(source_id).reused);
}

namespace {

/// Renders a dotted cover, a page with a drawing, and a typed page.
class CoverPdfAdapter final : public kc::extraction::PdfAdapter {
 public:
  [[nodiscard]] std::string_view name() const noexcept override { return "cover-fixture"; }

  [[nodiscard]] std::vector<kc::extraction::RenderedPage> render_pages(
      const std::filesystem::path&, const std::filesystem::path& output_directory) override {
    kc::test::PageImage cover(10U);
    for (std::size_t y = 20; y < kc::test::PageImage::height; y += 90U) cover.fill(40U, y, 12U, 12U, 255U);
    std::vector<kc::extraction::RenderedPage> pages;
    for (const std::uint32_t number : {1U, 2U, 3U}) {
      const auto path = output_directory / ("cover-" + std::to_string(number) + ".png");
      (number == 2U ? kc::test::PageImage().fill(100U, 100U, 30U, 3U) : cover).save(path);
      pages.push_back({number, path});
    }
    return pages;
  }

  [[nodiscard]] std::optional<std::string> extract_native_text(
      const std::filesystem::path&, const std::uint32_t page_number,
      const std::filesystem::path&) override {
    if (page_number == 3U) return "Typed text on a decorated page";
    return std::nullopt;
  }
};

class NoTextOcrProvider final : public kc::extraction::OcrProvider {
 public:
  [[nodiscard]] std::string_view name() const noexcept override { return "no-text"; }
  [[nodiscard]] kc::extraction::OcrResult recognize(const std::filesystem::path&) override {
    return {.error_message = "found no text"};
  }
};

/// Reads the same caption from every page it is asked about, except images
/// named in `unreadable`, where the engine itself fails.
class CaptionOcrProvider final : public kc::extraction::OcrProvider {
 public:
  [[nodiscard]] std::string_view name() const noexcept override { return "caption"; }
  [[nodiscard]] kc::extraction::OcrResult recognize(const std::filesystem::path& image) override {
    images.push_back(image);
    if (image.filename() == unreadable) throw kc::extraction::AdapterError("intentional failure");
    return {.succeeded = true, .text = "Drawing caption"};
  }
  std::vector<std::filesystem::path> images;
  std::string unreadable;
};

}  // namespace

TEST_CASE("a page with nothing on it is blank, not failed", "[blank-page]") {
  using kc::domain::TextStatus;
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  const auto pdf_path = temporary.path() / "notes.pdf";
  write_file(pdf_path, "%PDF cover fixture");
  kc::source_import::SourceImporter importer(root);
  const auto source = importer.import_file(pdf_path).source.source_id;
  kc::extraction::Extractor extractor(root, std::make_unique<CoverPdfAdapter>(),
                                      std::make_unique<NoTextOcrProvider>());

  // The drawing has no text either, but it must stay visible as a failure.
  const auto result = extractor.extract(source);
  REQUIRE(result.pages.size() == 3U);
  CHECK(result.pages[0].text_status == TextStatus::blank);
  CHECK(result.pages[1].text_status == TextStatus::failed);
  CHECK(result.pages[2].text_status == TextStatus::native);
  CHECK(result.failed_pages == 1U);
  CHECK(result.ocr_error == "Page 2 (no-text): found no text");
  const auto reused = extractor.extract(source);
  CHECK(reused.reused);
  CHECK(reused.pages[0].text_status == TextStatus::blank);
  CHECK(reused.failed_pages == 1U);

  // Once the drawing is transcribed, nothing about the cover needs work.
  kc::review::ReviewService reviewer(root);
  static_cast<void>(reviewer.correct_page_text(source, 2, "Drawing of a typed page\n"));
  CHECK(reviewer.export_pending_pages(source, temporary.path() / "batch").pages.empty());
  CHECK_THROWS_AS(reviewer.accept_page_text(source, 1), kc::review::ReviewError);
  const auto evidence = kc::compiler::Compiler(root).select_evidence(
      {.concept_title = "Typed page", .source_ids = {source}});
  for (const auto& page : evidence) CHECK(page.page_number != 1U);

  // A reviewer who does see something there can still transcribe it.
  static_cast<void>(reviewer.correct_page_text(source, 1, "Notebook title\n"));
  CHECK(reviewer.review_extraction(source).pages[0].text_status == TextStatus::reviewed);
}

TEST_CASE("retrying failed pages rechecks only them and keeps reviews", "[blank-page][retry-failed]") {
  using kc::domain::TextStatus;
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  const auto pdf_path = temporary.path() / "notes.pdf";
  write_file(pdf_path, "%PDF cover fixture");
  kc::source_import::SourceImporter importer(root);
  const auto source = importer.import_file(pdf_path).source.source_id;
  const auto first = kc::extraction::Extractor(root, std::make_unique<CoverPdfAdapter>(),
                                               std::make_unique<NoTextOcrProvider>())
                         .extract(source);
  REQUIRE(first.pages.size() == 3U);

  // A project extracted before blank pages had their own status: the cover
  // is failed. The typed page has been reviewed since.
  {
    kc::storage::Database database(initialized.state_path);
    database.execute("UPDATE source_pages SET text_status = 'failed' WHERE page_number = 1");
  }
  kc::review::ReviewService reviewer(root);
  static_cast<void>(reviewer.correct_page_text(source, 3, "Reviewed typed page\n"));

  auto ocr = std::make_unique<CaptionOcrProvider>();
  auto* caption = ocr.get();
  caption->unreadable = "page-0001.png";
  kc::extraction::Extractor extractor(root, std::make_unique<FailingPdfAdapter>(), std::move(ocr));
  // The renderer fails if called: a retry reads the images it already has.
  const auto retried = extractor.retry_failed_pages(source);
  CHECK_FALSE(retried.reused);
  CHECK(retried.retried_pages == 2U);
  CHECK(retried.failed_pages == 0U);
  // OCR sees both failed pages, and only them. It fails on the cover, so the
  // blank check decides there, as it does in a normal extraction.
  REQUIRE(caption->images.size() == 2U);
  CHECK(caption->images[0].filename() == "page-0001.png");
  CHECK(caption->images[1].filename() == "page-0002.png");

  const auto pages = reviewer.review_extraction(source).pages;
  REQUIRE(pages.size() == 3U);
  CHECK(pages[0].text_status == TextStatus::blank);
  CHECK(pages[1].text_status == TextStatus::ocr_unreviewed);
  CHECK(pages[1].text == "Drawing caption");
  CHECK(pages[2].text_status == TextStatus::reviewed);
  CHECK(pages[2].text == "Reviewed typed page\n");
  for (std::size_t index = 0; index < pages.size(); ++index) {
    CHECK(pages[index].page_id == first.pages[index].page_id);
  }

  // Nothing is left to recheck, so nothing runs.
  const auto again = extractor.retry_failed_pages(source);
  CHECK(again.reused);
  CHECK(again.retried_pages == 0U);
  CHECK(caption->images.size() == 2U);
}

TEST_CASE("a retry keeps text OCR reads from a page that looks blank", "[blank-page][retry-failed]") {
  using kc::domain::TextStatus;
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  const auto pdf_path = temporary.path() / "notes.pdf";
  write_file(pdf_path, "%PDF cover fixture");
  kc::source_import::SourceImporter importer(root);

  // What a normal extraction decides when OCR can read the cover.
  const auto fresh = importer.import_file(pdf_path).source.source_id;
  const auto normal = kc::extraction::Extractor(root, std::make_unique<CoverPdfAdapter>(),
                                                std::make_unique<CaptionOcrProvider>())
                          .extract(fresh);
  REQUIRE(normal.pages.size() == 3U);

  // The same document, whose cover and drawing failed earlier, with the typed
  // page reviewed since.
  const auto source = importer.import_file(pdf_path).source.source_id;
  static_cast<void>(kc::extraction::Extractor(root, std::make_unique<CoverPdfAdapter>(),
                                              std::make_unique<NoTextOcrProvider>())
                        .extract(source));
  {
    kc::storage::Database database(initialized.state_path);
    database.execute("UPDATE source_pages SET text_status = 'failed' WHERE text_status = 'blank'");
  }
  kc::review::ReviewService reviewer(root);
  static_cast<void>(reviewer.correct_page_text(source, 3, "Reviewed typed page\n"));
  const auto before = reviewer.review_extraction(source).pages;
  // Without this, the test would not show that OCR takes precedence.
  REQUIRE(before[0].text_status == TextStatus::failed);
  REQUIRE(kc::extraction::is_blank_page(root / before[0].image_path.value()));

  const auto retried = kc::extraction::Extractor(root, std::make_unique<FailingPdfAdapter>(),
                                                 std::make_unique<CaptionOcrProvider>())
                           .retry_failed_pages(source);
  CHECK(retried.retried_pages == 2U);
  CHECK(retried.failed_pages == 0U);
  const auto after = reviewer.review_extraction(source).pages;
  for (const std::size_t index : {0U, 1U}) {
    CHECK(after[index].text_status == TextStatus::ocr_unreviewed);
    CHECK(after[index].text == "Drawing caption");
    CHECK(after[index].text_status == normal.pages[index].text_status);
    CHECK(after[index].text == normal.pages[index].text);
    CHECK(after[index].extraction_method == normal.pages[index].extraction_method);
  }
  CHECK(after[2].text_status == TextStatus::reviewed);
  CHECK(after[2].text == "Reviewed typed page\n");
  CHECK(after[2].page_id == before[2].page_id);
  CHECK(after[2].image_sha256 == before[2].image_sha256);
}

TEST_CASE("a failed page that is still unreadable stays failed after a retry", "[retry-failed]") {
  using kc::domain::TextStatus;
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  static_cast<void>(kc::storage::initialize_project(init_options(root)));
  const auto pdf_path = temporary.path() / "notes.pdf";
  write_file(pdf_path, "%PDF cover fixture");
  kc::source_import::SourceImporter importer(root);
  const auto source = importer.import_file(pdf_path).source.source_id;
  kc::extraction::Extractor extractor(root, std::make_unique<CoverPdfAdapter>(),
                                      std::make_unique<NoTextOcrProvider>());
  static_cast<void>(extractor.extract(source));

  const auto retried = extractor.retry_failed_pages(source);
  CHECK(retried.retried_pages == 1U);
  CHECK(retried.failed_pages == 1U);
  CHECK(retried.ocr_error == "Page 2 (no-text): found no text");
  CHECK(kc::review::ReviewService(root).review_extraction(source).pages[1].text_status ==
        TextStatus::failed);
}
