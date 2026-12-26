#include "kc/domain/id.hpp"
#include "kc/extraction/extractor.hpp"
#include "kc/import/integrity.hpp"
#include "kc/import/sha256.hpp"
#include "kc/import/source_importer.hpp"
#include "kc/review/review_service.hpp"
#include "kc/storage/database.hpp"
#include "kc/storage/project_initializer.hpp"
#include "../page_image_fixture.hpp"
#include "../test_support.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

kc::storage::InitOptions init_options(const std::filesystem::path& root) {
  return {.project_root = root,
          .vault_path = "vault",
          .migration_directory = KC_TEST_MIGRATIONS_DIR};
}

void write_file(const std::filesystem::path& path,
                const std::string_view content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << content;
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

/// Quote a test-controlled string for direct SQL fixture construction.
std::string sql_string(const std::string_view value) {
  std::string quoted{"'"};
  for (const auto character : value) {
    quoted.push_back(character);
    if (character == '\'') {
      quoted.push_back('\'');
    }
  }
  quoted.push_back('\'');
  return quoted;
}

struct ReviewFixture {
  kc::source_import::ImportResult imported;
  kc::domain::ExtractedPage page;
  kc::domain::ProposalId proposal_id;
};

ReviewFixture seed_review_fixture(const std::filesystem::path& root,
                                  kc::storage::Database& database) {
  const auto source_path = root / "incoming" / "Probability Notes.txt";
  write_file(source_path, "A Markov chain has the Markov property.\n");
  kc::source_import::SourceImporter importer(root);
  auto imported = importer.import_file(source_path);
  kc::extraction::Extractor extractor(root);
  const auto extracted = extractor.extract(imported.source.source_id);
  REQUIRE(extracted.pages.size() == 1U);
  auto page = extracted.pages.front();

  // A retained image path makes the review test exercise the same combined
  // image/text/status contract used for PDFs without requiring Poppler.
  const auto image_path = std::filesystem::path(".knowledge-compiler/pages") /
                          page.page_id.value / "page-0001.png";
  write_file(root / image_path, "review image fixture");
  database.execute("UPDATE source_pages SET image_path = " +
                   sql_string(image_path.generic_string()) +
                   " , image_sha256 = " + sql_string(kc::source_import::sha256_text("review image fixture")) +
                   " WHERE page_id = " + sql_string(page.page_id.value));
  page.image_path = image_path;

  const nlohmann::json payload = {
      {"schema_version", 1},
      {"operation", "create_article"},
      {"article",
       {{"title", "Markov Chains"},
        {"slug", "markov-chains"},
        {"aliases", nlohmann::json::array({"Markov chain"})}}},
      {"sections",
       nlohmann::json::array(
           {{{"key", "working_explanation"},
             {"heading", "My working explanation"},
             {"blocks",
              nlohmann::json::array(
                  {{{"kind", "paragraph"},
                    {"text", "A Markov chain moves between states."},
                    {"citations",
                     nlohmann::json::array(
                         {{{"page_id", page.page_id.value},
                           {"start_char", 2},
                           {"end_char", 14},
                           {"quote", "Markov chain"}}})}}})}}})},
      {"related_concepts",
       nlohmann::json::array(
           {{{"title", "Conditional Probability"},
             {"reason", "Transitions use conditional probabilities."},
             {"citations",
              nlohmann::json::array(
                  {{{"page_id", page.page_id.value},
                    {"start_char", 2},
                    {"end_char", 14},
                    {"quote", "Markov chain"}}})}}})}};

  const auto proposal_id = kc::domain::generate_proposal_id();
  database.execute(
      "INSERT INTO proposals(proposal_id, operation, payload_json, status, "
      "created_at) VALUES (" +
      sql_string(proposal_id.value) + ", 'create_article', " +
      sql_string(payload.dump()) + ", 'pending', '2026-08-11T12:00:00Z')");
  database.execute(
      "INSERT INTO proposal_citations(proposal_id, section_key, block_index, "
      "page_id, start_char, end_char, quote) VALUES (" +
      sql_string(proposal_id.value) + ", 'working_explanation', 0, " +
      sql_string(page.page_id.value) + ", 2, 14, 'Markov chain')");
  database.execute(
      "INSERT INTO proposal_citations(proposal_id, section_key, block_index, "
      "page_id, start_char, end_char, quote) VALUES (" +
      sql_string(proposal_id.value) + ", 'related_concepts', 0, " +
      sql_string(page.page_id.value) + ", 2, 14, 'Markov chain')");

  return {.imported = std::move(imported),
          .page = std::move(page),
          .proposal_id = proposal_id};
}

}  // namespace

TEST_CASE("extraction review keeps image text and status together and corrects safely") {
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  kc::storage::Database database(initialized.state_path);

  const auto source_path = root / "incoming" / "Probability Notes.txt";
  write_file(source_path, "OCR says Markov chaim.\n");
  kc::source_import::SourceImporter importer(root);
  const auto imported = importer.import_file(source_path);
  kc::extraction::Extractor extractor(root);
  const auto extracted = extractor.extract(imported.source.source_id);
  REQUIRE(extracted.pages.size() == 1U);
  const auto image_path = std::filesystem::path(".knowledge-compiler/pages") /
                          extracted.pages.front().page_id.value / "page-0001.png";
  write_file(root / image_path, "review image fixture");
  database.execute("UPDATE source_pages SET image_path = " +
                   sql_string(image_path.generic_string()) +
                   " , image_sha256 = " + sql_string(kc::source_import::sha256_text("review image fixture")) +
                   " WHERE page_id = " +
                   sql_string(extracted.pages.front().page_id.value));

  kc::review::ReviewService reviewer(root);
  const auto before = reviewer.review_extraction(imported.source.source_id);
  REQUIRE(before.pages.size() == 1U);
  CHECK(before.pages.front().image_path == image_path);
  CHECK(before.pages.front().text == "OCR says Markov chaim.\n");
  CHECK(before.pages.front().text_status == kc::domain::TextStatus::native);

  const std::string corrected = "These notes explain a Markov chain.\n";
  const auto correction = reviewer.correct_page_text(
      imported.source.source_id, 1, corrected);
  CHECK(correction.page_id == extracted.pages.front().page_id);
  CHECK(correction.text_sha256 == kc::source_import::sha256_text(corrected));

  const auto after = reviewer.review_extraction(imported.source.source_id);
  CHECK(after.pages.front().image_path == image_path);
  CHECK(after.pages.front().text == corrected);
  CHECK(after.pages.front().text_status == kc::domain::TextStatus::reviewed);
  CHECK_THROWS_AS(reviewer.correct_page_text(imported.source.source_id, 1, " \n"),
                  kc::review::ReviewError);
}

TEST_CASE("proposal review exposes cited pages and review never edits articles") {
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  kc::storage::Database database(initialized.state_path);
  const auto fixture = seed_review_fixture(root, database);

  const auto user_article = root / "vault" / "My Article.md";
  const std::string original_article = "# My article\n\nUser-owned bytes.\n";
  write_file(user_article, original_article);

  kc::review::ReviewService reviewer(root);
  const auto review = reviewer.review_proposal(fixture.proposal_id);
  CHECK(review.summary.status == kc::domain::ProposalStatus::pending);
  CHECK(review.proposal.sections.front().heading == "My working explanation");
  REQUIRE(review.citation_evidence.size() == 2U);
  CHECK(review.citation_evidence.front().page_number == 1U);
  CHECK(review.citation_evidence.front().image_path == fixture.page.image_path);
  CHECK(review.citation_evidence.front().extracted_text == fixture.page.text);
  CHECK(review.citation_evidence.front().citation.quote == "Markov chain");

  const auto pending =
      reviewer.list_proposals(kc::domain::ProposalStatus::pending);
  REQUIRE(pending.size() == 1U);
  CHECK(pending.front().proposal_id == fixture.proposal_id);

  reviewer.reject_proposal(fixture.proposal_id, "Needs a clearer example");
  const auto rejected =
      reviewer.list_proposals(kc::domain::ProposalStatus::rejected);
  REQUIRE(rejected.size() == 1U);
  CHECK(rejected.front().review_reason == "Needs a clearer example");
  CHECK(read_file(user_article) == original_article);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM articles") == 0);
  CHECK_THROWS_AS(
      reviewer.reject_proposal(fixture.proposal_id, "second decision"),
      kc::review::ReviewError);

  // Rejected evidence remains immutable, but correction gets a new current
  // identity so the extraction error can be fixed without losing history.
  const auto correction = reviewer.correct_page_text(
      fixture.imported.source.source_id, 1, "Changed later");
  CHECK(correction.page_id != fixture.page.page_id);
  CHECK(correction.previous_page_id == fixture.page.page_id);
  CHECK(reviewer.review_proposal(fixture.proposal_id).citation_evidence.front().extracted_text == fixture.page.text);
  CHECK(reviewer.review_extraction(fixture.imported.source.source_id).pages.front().text == "Changed later");
  CHECK(read_file(user_article) == original_article);
}

namespace {
/// Record direct argument vectors without starting the user's GUI viewer.
class ImageOpenRunner final : public kc::extraction::CommandRunner {
 public:
  std::string program;
  std::vector<std::string> arguments;
  int result{0};
  int run(std::string_view executable, const std::vector<std::string>& args) override {
    program = executable;
    arguments = args;
    return result;
  }
};
}  // namespace

TEST_CASE("OCR acceptance keeps exact inspected text and image opening uses verified absolute argv", "[review-preview]") {
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project with spaces";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  kc::storage::Database database(initialized.state_path);
  const auto fixture = seed_review_fixture(root,database);
  // Delete synthetic proposals so this case exercises an uncited OCR page.
  database.execute("DELETE FROM proposal_citations; DELETE FROM proposals; UPDATE source_pages SET text_status='ocr_unreviewed'");
  kc::review::ReviewService reviewer(root);
  const auto before = reviewer.review_extraction(fixture.imported.source.source_id);
  REQUIRE(before.pages.size() == 1U);
  const auto accepted = reviewer.accept_page_text(fixture.imported.source.source_id,1);
  CHECK(accepted.page_id == before.pages.front().page_id);
  CHECK(accepted.text_sha256 == kc::source_import::sha256_text(before.pages.front().text));
  const auto after = reviewer.review_extraction(fixture.imported.source.source_id);
  CHECK(after.pages.front().text == before.pages.front().text);
  CHECK(after.pages.front().text_status == kc::domain::TextStatus::reviewed);
  CHECK(reviewer.accept_page_text(fixture.imported.source.source_id,1).page_id == accepted.page_id);
  CHECK(database.scalar_integer("SELECT evidence_revision FROM source_pages") == 1);
  ImageOpenRunner opener;
  const auto image = reviewer.open_page_image(fixture.imported.source.source_id,1,opener);
  CHECK(image.is_absolute());
  CHECK(image == std::filesystem::absolute(root / *fixture.page.image_path));
  CHECK(opener.arguments.back() == image.string());
#if defined(__APPLE__)
  CHECK(opener.program == "/usr/bin/open");
  CHECK(opener.arguments.front() == "--");
#endif
  // Opening a captured inspection uses its matching image/text even if a
  // later extraction points the current page at a different retained image.
  const auto newer_image = root / ".knowledge-compiler/pages/newer.png";
  write_file(newer_image,"review image fixture");
  database.execute("UPDATE source_pages SET image_path='.knowledge-compiler/pages/newer.png'");
  CHECK(reviewer.open_page_image(after.pages.front(),opener) == image);
  CHECK(opener.arguments.back() == image.string());
  opener.result = 1;
  CHECK_THROWS_AS(reviewer.open_page_image(fixture.imported.source.source_id,1,opener),kc::review::ReviewError);
  CHECK_THROWS_AS(reviewer.page_image(fixture.imported.source.source_id,2),kc::review::ReviewError);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM apply_runs") == 0);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM articles") == 0);
}

TEST_CASE("cited OCR corrections preserve rejected and superseded evidence while selecting the new page", "[review-preview]") {
  const auto status = GENERATE("pending","approved","rejected","superseded");
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  kc::storage::Database database(initialized.state_path);
  const auto fixture = seed_review_fixture(root,database);
  database.execute("UPDATE proposals SET status = " + sql_string(status));
  kc::review::ReviewService reviewer(root);
  const auto correction = reviewer.correct_page_text(fixture.imported.source.source_id,1,"Corrected Markov chain learning.\n");
  CHECK(correction.previous_page_id == fixture.page.page_id);
  CHECK(correction.page_id != fixture.page.page_id);
  CHECK(database.scalar_text("SELECT text FROM source_pages WHERE is_current=0") == fixture.page.text);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM source_pages WHERE is_current=1") == 1);
  CHECK(reviewer.review_extraction(fixture.imported.source.source_id).pages.front().page_id == correction.page_id);
  const auto history = reviewer.review_proposal(fixture.proposal_id);
  CHECK(history.citation_evidence.front().citation.page_id == fixture.page.page_id);
  CHECK(history.citation_evidence.front().extracted_text == fixture.page.text);
  CHECK(history.citation_evidence.front().image_path == fixture.page.image_path);
  CHECK(std::filesystem::exists(root / *fixture.page.image_path));
  CHECK_THROWS_AS(reviewer.correct_page_text(fixture.imported.source.source_id,1,"Unexpected stale acceptance",fixture.page.page_id),kc::review::ReviewError);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM articles") == 0);
}

TEST_CASE("correction preview shows the change without granting review, and submission keeps OCR provenance", "[review-preview]") {
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  kc::storage::Database database(initialized.state_path);
  const auto fixture = seed_review_fixture(root, database);
  const auto& source_id = fixture.imported.source.source_id;
  // Model a forced-OCR draft. The fixture's proposal cites the page, so the
  // submission must also retain the draft as historical evidence.
  database.execute("UPDATE source_pages SET text_status='ocr_unreviewed', extraction_method='ocr', force_ocr=1");
  const auto draft_hash = kc::source_import::sha256_text(fixture.page.text);
  const std::string corrected = "A Markov chain has the Markov property, P(X|Y).\n";

  kc::review::ReviewService reviewer(root);
  const auto preview = reviewer.preview_page_correction(source_id, 1, corrected, draft_hash);
  CHECK(preview.page.page_id == fixture.page.page_id);
  CHECK(preview.page.image_path == fixture.page.image_path);
  CHECK(preview.page.extraction_method == kc::domain::ExtractionMethod::ocr);
  CHECK(preview.draft_text_sha256 == draft_hash);
  CHECK(preview.corrected_text_sha256 == kc::source_import::sha256_text(corrected));
  CHECK_FALSE(preview.unchanged);
  CHECK(preview.creates_new_page_identity);
  CHECK_FALSE(preview.compile_eligible_now);
  CHECK(preview.diff.find("-" + fixture.page.text) != std::string::npos);
  CHECK(preview.diff.find("+" + corrected) != std::string::npos);

  // Previewing is read-only: unreviewed OCR stays excluded from compilation.
  CHECK(database.scalar_text("SELECT text_status FROM source_pages") == "ocr_unreviewed");
  CHECK(database.scalar_integer("SELECT evidence_revision FROM source_pages") == 0);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM source_pages") == 1);
  const auto still_draft = reviewer.review_extraction(source_id).pages.front();
  CHECK(kc::domain::needs_extraction_review(still_draft.text_status, still_draft.require_review));

  // Unchanged text is reported as such, and the same validation as submission
  // applies, including malformed hash expectations.
  CHECK(reviewer.preview_page_correction(source_id, 1, fixture.page.text).unchanged);
  CHECK(reviewer.preview_page_correction(source_id, 1, fixture.page.text).diff.empty());
  CHECK_THROWS_AS(reviewer.preview_page_correction(source_id, 1, " \n"), kc::review::ReviewError);
  CHECK_THROWS_AS(reviewer.preview_page_correction(source_id, 2, corrected), kc::review::ReviewError);
  CHECK_THROWS_AS(reviewer.preview_page_correction(source_id, 1, corrected, std::string("ABC")),
                  kc::review::ReviewError);

  const auto submitted = reviewer.correct_page_text(source_id, 1, corrected, std::nullopt, draft_hash);
  CHECK(submitted.previous_page_id == fixture.page.page_id);
  CHECK(submitted.text_sha256 == preview.corrected_text_sha256);
  const auto after = reviewer.review_extraction(source_id).pages.front();
  CHECK(after.page_id == submitted.page_id);
  CHECK(after.text == corrected);
  CHECK(after.text_status == kc::domain::TextStatus::reviewed);
  CHECK(after.extraction_method == kc::domain::ExtractionMethod::ocr);
  CHECK(after.page_number == 1U);
  CHECK(after.image_path == fixture.page.image_path);
  CHECK(after.image_sha256 == preview.page.image_sha256);
  CHECK(database.scalar_integer("SELECT force_ocr FROM source_pages WHERE is_current=1") == 1);
  CHECK(database.scalar_text("SELECT text FROM source_pages WHERE is_current=0") == fixture.page.text);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM articles") == 0);
}

TEST_CASE("an exported draft hash rejects preview, correction, and acceptance after the draft changes", "[review-preview]") {
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  kc::storage::Database database(initialized.state_path);
  const auto fixture = seed_review_fixture(root, database);
  database.execute("DELETE FROM proposal_citations; DELETE FROM proposals; "
                   "UPDATE source_pages SET text_status='ocr_unreviewed', extraction_method='ocr'");
  const auto& source_id = fixture.imported.source.source_id;
  const auto exported_hash = kc::source_import::sha256_text(fixture.page.text);

  // Simulate a re-extraction that replaced the draft after it was exported.
  const std::string newer = "Newer OCR draft.\n";
  database.execute("UPDATE source_pages SET text = " + sql_string(newer) + ", text_sha256 = " +
                   sql_string(kc::source_import::sha256_text(newer)) +
                   ", evidence_revision = evidence_revision + 1");

  kc::review::ReviewService reviewer(root);
  const auto expect_stale = [&](const auto& action) {
    try {
      action();
      FAIL("stale draft was not rejected");
    } catch (const kc::review::ReviewError& error) {
      CHECK(error.kind() == kc::review::ReviewErrorKind::invalid_state);
    }
  };
  expect_stale([&] { static_cast<void>(reviewer.preview_page_correction(source_id, 1, "Fixed.\n", exported_hash)); });
  expect_stale([&] { static_cast<void>(reviewer.correct_page_text(source_id, 1, "Fixed.\n", std::nullopt, exported_hash)); });
  expect_stale([&] { static_cast<void>(reviewer.accept_page_text(source_id, 1, exported_hash)); });
  CHECK(database.scalar_text("SELECT text FROM source_pages") == newer);
  CHECK(database.scalar_text("SELECT text_status FROM source_pages") == "ocr_unreviewed");

  // The current draft's hash still works for acceptance.
  const auto accepted = reviewer.accept_page_text(source_id, 1, kc::source_import::sha256_text(newer));
  CHECK(accepted.text_sha256 == kc::source_import::sha256_text(newer));
  CHECK(database.scalar_text("SELECT text_status FROM source_pages") == "reviewed");
  CHECK(database.scalar_text("SELECT extraction_method FROM source_pages") == "ocr");
}

namespace {

/// Two pending OCR pages, one failed page, and one typed page that needs no review.
kc::domain::SourceId seed_batch_source(const std::filesystem::path& root,
                                       kc::storage::Database& database) {
  const auto input = root / "incoming" / "notes.txt";
  write_file(input, "Page four is typed.\n");
  kc::source_import::SourceImporter importer(root);
  const auto imported = importer.import_file(input);
  static_cast<void>(kc::extraction::Extractor(root).extract(imported.source.source_id));
  database.execute("UPDATE source_pages SET page_number = 4");
  const auto image = std::filesystem::path(".knowledge-compiler/pages/batch.png");
  write_file(root / image, "image");
  const auto add = [&](const int number, const std::string_view text, const std::string_view status) {
    database.execute(
        "INSERT INTO source_pages(page_id,source_version_id,page_number,image_path,image_sha256,"
        "text,text_status,text_sha256,extraction_method) VALUES (" +
        sql_string(kc::domain::generate_page_id().value) + "," +
        sql_string(imported.version.source_version_id.value) + "," + std::to_string(number) + "," +
        sql_string(image.generic_string()) + "," + sql_string(kc::source_import::sha256_text("image")) +
        "," + sql_string(text) + "," + sql_string(status) + "," +
        sql_string(kc::source_import::sha256_text(text)) + ",'ocr')");
  };
  add(1, "", "failed");
  add(2, "belifa baed on enidere\n", "ocr_unreviewed");
  add(3, "Bayes theorem\n", "ocr_unreviewed");
  return imported.source.source_id;
}

std::string page_state(kc::storage::Database& database) {
  return database.scalar_text(
      "SELECT group_concat(page_number || ':' || text_status || ':' || evidence_revision, ' ') FROM "
      "(SELECT * FROM source_pages WHERE is_current = 1 ORDER BY page_number)");
}

}  // namespace

TEST_CASE("batch review submits only edited pages and can be rerun", "[batch-review]") {
  using Outcome = kc::review::BatchPageOutcome;
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  kc::storage::Database database(initialized.state_path);
  const auto source_id = seed_batch_source(root, database);
  kc::review::ReviewService reviewer(root);
  const auto folder = temporary.path() / "batch";

  const auto before = page_state(database);
  const auto exported = reviewer.export_pending_pages(source_id, folder);
  REQUIRE(exported.pages.size() == 3U);  // The typed page 4 is left out.
  CHECK(page_state(database) == before);
  CHECK(read_file(folder / "page-0002.txt") == "belifa baed on enidere\n");
  CHECK(read_file(folder / "page-0002.png") == "image");
  CHECK_THROWS_AS(reviewer.export_pending_pages(source_id, folder), kc::review::ReviewError);

  // Page 3 was only re-saved by an editor, which must not count as a review.
  write_file(folder / "page-0002.txt", "belief based on evidence\n");
  write_file(folder / "page-0003.txt", "Bayes theorem\r\n\r\n");
  const auto first = reviewer.submit_exported_pages(source_id, folder);
  REQUIRE(first.size() == 3U);
  CHECK(first[0].outcome == Outcome::unedited);
  CHECK(first[1].outcome == Outcome::corrected);
  CHECK(first[2].outcome == Outcome::unedited);
  CHECK(page_state(database) == "1:failed:0 2:reviewed:1 3:ocr_unreviewed:0 4:native:0");

  // Accepting unedited drafts keeps the draft's exact text, leaves the blank
  // failed page pending, and does not resubmit page 2.
  const auto second = reviewer.submit_exported_pages(source_id, folder, true);
  CHECK(second[0].outcome == Outcome::unedited);
  CHECK(second[1].outcome == Outcome::already_reviewed);
  CHECK(second[2].outcome == Outcome::accepted);
  CHECK(page_state(database) == "1:failed:0 2:reviewed:1 3:reviewed:1 4:native:0");
  CHECK(database.scalar_text("SELECT text FROM source_pages WHERE page_number = 3") == "Bayes theorem\n");
}

TEST_CASE("a refused batch page keeps newer text and does not block others", "[batch-review]") {
  using Outcome = kc::review::BatchPageOutcome;
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  kc::storage::Database database(initialized.state_path);
  const auto source_id = seed_batch_source(root, database);
  kc::review::ReviewService reviewer(root);
  const auto folder = temporary.path() / "batch";
  static_cast<void>(reviewer.export_pending_pages(source_id, folder));

  // Page 2 changes after export, page 1 is unreadable text, page 3 is fine.
  static_cast<void>(reviewer.correct_page_text(source_id, 2, "Newer correction\n"));
  write_file(folder / "page-0001.txt", "bad \xff bytes");
  write_file(folder / "page-0002.txt", "Stale correction\n");
  write_file(folder / "page-0003.txt", "Bayes' theorem\n");
  const auto results = reviewer.submit_exported_pages(source_id, folder);
  REQUIRE(results[0].failure);
  CHECK(results[0].failure->kind == kc::review::ReviewErrorKind::invalid_input);
  REQUIRE(results[1].failure);
  CHECK(results[1].failure->kind == kc::review::ReviewErrorKind::invalid_state);
  CHECK(results[2].outcome == Outcome::corrected);
  CHECK(database.scalar_text("SELECT text FROM source_pages WHERE page_number = 2") == "Newer correction\n");
  CHECK(page_state(database) == "1:failed:0 2:reviewed:1 3:reviewed:1 4:native:0");

  // An unedited but outdated draft is not accepted over the newer text either.
  write_file(folder / "page-0002.txt", "belifa baed on enidere\n");
  std::filesystem::remove(folder / "page-0003.txt");
  const auto accepted = reviewer.submit_exported_pages(source_id, folder, true);
  CHECK(accepted[1].outcome == Outcome::failed);
  CHECK(accepted[2].outcome == Outcome::failed);
  CHECK(database.scalar_text("SELECT text FROM source_pages WHERE page_number = 2") == "Newer correction\n");

  // A blank mark can retain both the page ID and the empty draft hash.
  const auto page = reviewer.review_extraction(source_id).pages.front();
  static_cast<void>(reviewer.mark_page_blank(source_id, 1, page.page_id,
                                             kc::source_import::sha256_text(page.text)));
  write_file(folder / "page-0001.txt", "Late edit");
  CHECK(reviewer.submit_exported_pages(source_id, folder)[0].outcome == Outcome::failed);
  CHECK(database.scalar_text("SELECT text_status FROM source_pages WHERE page_number = 1") == "blank");

  // A folder never applies to another source or a newer source revision.
  const auto other_file = temporary.path() / "other.txt";
  write_file(other_file, "Other notes\n");
  kc::source_import::SourceImporter importer(root);
  const auto other = importer.import_file(other_file);
  static_cast<void>(kc::extraction::Extractor(root).extract(other.source.source_id));
  CHECK_THROWS_AS(reviewer.submit_exported_pages(other.source.source_id, folder), kc::review::ReviewError);
  static_cast<void>(importer.import_file(other_file, {.source_id = source_id}));
  static_cast<void>(kc::extraction::Extractor(root).extract(source_id));
  CHECK_THROWS_AS(reviewer.submit_exported_pages(source_id, folder), kc::review::ReviewError);
}

namespace {

/// Replies in order; an empty optional simulates a provider failure.
class ScriptedModel final : public kc::models::LanguageModel {
 public:
  std::vector<std::optional<std::string>> replies;
  std::vector<kc::models::LanguageModelRequest> requests;
  [[nodiscard]] std::string_view provider_name() const noexcept override { return "fixture"; }
  [[nodiscard]] std::string_view model_name() const noexcept override { return "fixture-vision"; }
  [[nodiscard]] kc::models::LanguageModelResponse generate(
      const kc::models::LanguageModelRequest& request) override {
    requests.push_back(request);
    const auto reply = replies.at(requests.size() - 1U);
    if (!reply) throw kc::models::ModelAdapterError("fixture failure");
    return {*reply};
  }
};

}  // namespace

TEST_CASE("suggestions stay out of review state until their pages are accepted", "[batch-review][page-suggestion]") {
  using Outcome = kc::review::BatchPageOutcome;
  using Suggestion = kc::review::SuggestionOutcome;
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  kc::storage::Database database(initialized.state_path);
  const auto source_id = seed_batch_source(root, database);
  kc::review::ReviewService reviewer(root);
  const auto folder = temporary.path() / "batch";
  static_cast<void>(reviewer.export_pending_pages(source_id, folder));
  const auto before = page_state(database);

  // The run survives one failed page, and a second run only fills that gap.
  ScriptedModel model;
  model.replies = {"Page one", std::nullopt, "Bayes' theorem", "belief based on evidence"};
  const auto first = reviewer.suggest_exported_pages(source_id, folder, model);
  REQUIRE(first.size() == 3U);
  CHECK(first[0].outcome == Suggestion::suggested);
  CHECK(first[1].outcome == Suggestion::failed);
  CHECK(first[2].outcome == Suggestion::suggested);
  const auto second = reviewer.suggest_exported_pages(source_id, folder, model);
  CHECK(second[0].outcome == Suggestion::already_suggested);
  CHECK(second[1].outcome == Suggestion::suggested);
  REQUIRE(model.requests.size() == 4U);
  CHECK(model.requests[3].images == std::vector<std::string>{"image"});
  CHECK(model.requests[3].user_prompt.find("belifa baed") != std::string::npos);
  CHECK(read_file(folder / "page-0002.txt") == "belifa baed on enidere\n");
  CHECK(read_file(folder / "page-0002.suggested.txt") == "belief based on evidence\n");
  // The document covers suggestions from both runs, beside their images.
  const auto document = read_file(folder / kc::review::suggestion_review_name);
  CHECK(document.find("<img src=\"page-0001.png\"") != std::string::npos);
  CHECK(document.find("belief based on evidence") != std::string::npos);
  CHECK(document.find("Bayes' theorem") != std::string::npos);

  // Neither suggesting nor a plain submission makes a page usable.
  CHECK(reviewer.submit_exported_pages(source_id, folder)[1].outcome == Outcome::unedited);
  CHECK(page_state(database) == before);

  // An unknown page number refuses the whole command before anything is saved.
  CHECK_THROWS_AS(reviewer.submit_exported_pages(source_id, folder, false, {2, 9}), kc::review::ReviewError);
  CHECK(page_state(database) == before);

  // Only the listed page changes, including for a page OCR could not read.
  const auto accepted = reviewer.submit_exported_pages(source_id, folder, false, {1, 2});
  CHECK(accepted[0].outcome == Outcome::suggestion_accepted);
  CHECK(accepted[1].outcome == Outcome::suggestion_accepted);
  CHECK(accepted[2].outcome == Outcome::unedited);
  CHECK(page_state(database) == "1:reviewed:1 2:reviewed:1 3:ocr_unreviewed:0 4:native:0");
  CHECK(database.scalar_text("SELECT text FROM source_pages WHERE page_number = 2") == "belief based on evidence\n");

  // Repeating the command, or any later submission, leaves accepted pages alone.
  const auto repeated = reviewer.submit_exported_pages(source_id, folder, true, {1, 2});
  CHECK(repeated[0].outcome == Outcome::already_reviewed);
  CHECK(repeated[1].outcome == Outcome::already_reviewed);
  CHECK(repeated[2].outcome == Outcome::accepted);
  CHECK(database.scalar_text("SELECT text FROM source_pages WHERE page_number = 3") == "Bayes theorem\n");
  std::filesystem::remove(folder / "page-0002.txt");
  CHECK(reviewer.suggest_exported_pages(source_id, folder, model)[1].outcome == Suggestion::not_needed);
}

TEST_CASE("altered, stale, and competing suggestions are refused", "[batch-review][page-suggestion]") {
  using Outcome = kc::review::BatchPageOutcome;
  using Suggestion = kc::review::SuggestionOutcome;
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  kc::storage::Database database(initialized.state_path);
  const auto source_id = seed_batch_source(root, database);
  kc::review::ReviewService reviewer(root);
  const auto folder = temporary.path() / "batch";
  static_cast<void>(reviewer.export_pending_pages(source_id, folder));
  ScriptedModel model;
  model.replies = {"One", "Two", "Bayes theorem 5"};
  const auto suggested = reviewer.suggest_exported_pages(source_id, folder, model);
  // "Two" has none of the words OCR read on page 2, so that line may be missing.
  REQUIRE(suggested[1].flags.size() == 1U);
  CHECK(suggested[1].flags[0].missing == std::vector<std::string>{"belifa baed on enidere"});
  CHECK(suggested[1].flags[0].unmatched.empty());
  REQUIRE(suggested[2].flags.size() == 1U);
  // A rerun flags kept suggestions again without calling the model.
  CHECK(reviewer.suggest_exported_pages(source_id, folder, model)[2].flags.size() == 1U);
  CHECK(model.requests.size() == 3U);
  CHECK(suggested[2].unchecked.empty());

  // Page 1's suggestion was altered, page 2 changed after export, and page 3
  // has the reviewer's own edits.
  write_file(folder / "page-0001.suggested.txt", "One, altered\n");
  static_cast<void>(reviewer.correct_page_text(source_id, 2, "Newer correction\n"));
  write_file(folder / "page-0003.txt", "My own edit\n");
  const auto results = reviewer.submit_exported_pages(source_id, folder, false, {1, 2, 3});
  for (const auto& page : results) CHECK(page.outcome == Outcome::failed);
  CHECK(page_state(database) == "1:failed:0 2:reviewed:1 3:ocr_unreviewed:0 4:native:0");
  CHECK(database.scalar_text("SELECT text FROM source_pages WHERE page_number = 2") == "Newer correction\n");
  // The edit still submits on its own, and a rerun keeps the altered file.
  CHECK(reviewer.submit_exported_pages(source_id, folder)[2].outcome == Outcome::corrected);
  CHECK(reviewer.suggest_exported_pages(source_id, folder, model)[0].outcome == Suggestion::already_suggested);
  CHECK(read_file(folder / "page-0001.suggested.txt") == "One, altered\n");
}

TEST_CASE("suggestion run stops calling a model that keeps failing", "[page-suggestion]") {
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  kc::storage::Database database(initialized.state_path);
  const auto source_id = seed_batch_source(root, database);
  kc::review::ReviewService reviewer(root);
  const auto folder = temporary.path() / "batch";
  static_cast<void>(reviewer.export_pending_pages(source_id, folder));
  ScriptedModel model;
  model.replies = {std::nullopt, std::nullopt};
  const auto results = reviewer.suggest_exported_pages(source_id, folder, model);
  REQUIRE(results.size() == 3U);
  CHECK(model.requests.size() == 2U);
  CHECK(results[1].outcome == kc::review::SuggestionOutcome::failed);
  CHECK(results[2].outcome == kc::review::SuggestionOutcome::not_attempted);
  CHECK_FALSE(std::filesystem::exists(folder / "page-0001.suggested.txt"));
}

TEST_CASE("blank pages get no suggestion and unreadable suggestions are refused", "[page-suggestion][blank-page]") {
  using Suggestion = kc::review::SuggestionOutcome;
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  kc::storage::Database database(initialized.state_path);
  const auto source_id = seed_batch_source(root, database);
  // Page 1 failed before blank pages had a status. The other pages have a
  // draft, so they go to the model even though the fixture image is empty.
  const auto image = root / ".knowledge-compiler/pages/batch.png";
  kc::test::PageImage().save(image);
  database.execute("UPDATE source_pages SET image_sha256 = " +
                   sql_string(kc::source_import::sha256_file(image)) + " WHERE image_path IS NOT NULL");
  kc::review::ReviewService reviewer(root);
  const auto folder = temporary.path() / "batch";
  static_cast<void>(reviewer.export_pending_pages(source_id, folder));

  ScriptedModel model;
  model.replies = {"[illegible]", "Bayes [illegible]"};
  const auto suggested = reviewer.suggest_exported_pages(source_id, folder, model);
  REQUIRE(suggested.size() == 3U);
  CHECK(suggested[0].outcome == Suggestion::blank);
  CHECK(suggested[1].outcome == Suggestion::suggested);
  CHECK(model.requests.size() == 2U);
  CHECK_FALSE(std::filesystem::exists(folder / "page-0001.suggested.txt"));

  // Only the suggestion without any text is refused.
  const auto results = reviewer.submit_exported_pages(source_id, folder, false, {2, 3});
  REQUIRE(results[1].failure);
  CHECK(results[1].failure->kind == kc::review::ReviewErrorKind::invalid_input);
  CHECK(results[2].outcome == kc::review::BatchPageOutcome::suggestion_accepted);
  CHECK(page_state(database) == "1:failed:0 2:ocr_unreviewed:0 3:reviewed:1 4:native:0");
}

TEST_CASE("shared evidence still checks each owner, digest and file identity", "[review]") {
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path();
  const auto file = root / "scan.pdf";
  write_file(file, "first");
  std::filesystem::create_directory(root / "other");
  const auto digest = kc::source_import::sha256_text("first");
  kc::source_import::RetainedFiles files;
  files.verify(root, file, digest);
  files.verify(root, file, digest);
  CHECK_THROWS_AS(files.verify(root / "other", file, digest), std::invalid_argument);
  CHECK_THROWS_AS(files.verify(root, file, "wrong"), std::invalid_argument);

  // An equal-sized replacement with the original mtime must invalidate reuse.
  const auto modified = std::filesystem::last_write_time(file);
  std::filesystem::rename(file, root / "original");
  write_file(file, "other");
  std::filesystem::last_write_time(file, modified);
  CHECK_THROWS_AS(files.verify(root, file, digest), std::invalid_argument);
  files.verify(root, file, kc::source_import::sha256_text("other"));
  std::filesystem::remove(file);
  CHECK_THROWS_AS(files.verify(root, file, digest), std::invalid_argument);
}

TEST_CASE("reviewing the next page during a batch prevents its model call", "[page-suggestion]") {
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  kc::storage::Database database(initialized.state_path);
  const auto source = seed_batch_source(root, database);
  kc::review::ReviewService reviewer(root);
  const auto folder = temporary.path() / "batch";
  static_cast<void>(reviewer.export_pending_pages(source, folder));
  ScriptedModel model;
  model.replies = {"First", "Third"};
  const auto results = reviewer.suggest_exported_pages(source, folder, model, [&](const auto& item) {
    if (item.page_number == 1) static_cast<void>(reviewer.correct_page_text(source, 2, "Checked"));
  });
  REQUIRE(results.size() == 3U);
  CHECK(results[1].outcome == kc::review::SuggestionOutcome::not_needed);
  CHECK(model.requests.size() == 2U);
}
