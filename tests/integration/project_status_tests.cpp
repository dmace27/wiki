#include "kc/domain/id.hpp"
#include "kc/extraction/extractor.hpp"
#include "kc/import/source_importer.hpp"
#include "kc/review/review_service.hpp"
#include "kc/status/doctor.hpp"
#include "kc/status/project_status.hpp"
#include "kc/storage/database.hpp"
#include "kc/storage/project_initializer.hpp"
#include "../test_support.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

void write_file(const std::filesystem::path& path, const std::string_view content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << content;
}

std::filesystem::path initialized_project(const kc::test::TemporaryDirectory& temporary) {
  const auto root = temporary.path() / "project";
  static_cast<void>(kc::storage::initialize_project(
      {.project_root = root, .vault_path = "vault", .migration_directory = KC_TEST_MIGRATIONS_DIR}));
  return root;
}

kc::storage::Database open_state(const std::filesystem::path& root) {
  return kc::storage::Database(root / ".knowledge-compiler" / "state.sqlite");
}

/// Add one page row to a version directly, to build mixed review states.
void insert_page(kc::storage::Database& database, const std::string& version_id,
                 const int page_number, const std::string_view text_status,
                 const bool require_review, const bool is_current) {
  database.execute(
      "INSERT INTO source_pages(page_id, source_version_id, page_number, text, text_status, "
      "text_sha256, require_review, is_current) VALUES ('" +
      kc::domain::generate_page_id().value + "', '" + version_id + "', " +
      std::to_string(page_number) + ", 'text', '" + std::string(text_status) + "', 'sha', " +
      (require_review ? "1" : "0") + ", " + (is_current ? "1" : "0") + ")");
}

void insert_proposal(kc::storage::Database& database, const std::string_view status,
                     const std::string_view title) {
  const nlohmann::json payload{{"article", {{"title", title}}}};
  // Double single quotes so titles such as "Bayes' Rule" stay valid SQL.
  std::string quoted;
  for (const auto character : payload.dump()) {
    quoted.push_back(character);
    if (character == '\'') quoted.push_back('\'');
  }
  database.execute(
      "INSERT INTO proposals(proposal_id, operation, payload_json, status, created_at) "
      "VALUES ('" + kc::domain::generate_proposal_id().value + "', 'create_article', '" +
      quoted + "', '" + std::string(status) + "', '2026-12-21T12:00:00Z')");
}

const kc::status::DoctorCheck& find_check(const kc::status::DoctorReport& report,
                                          const std::string_view name) {
  const auto found = std::ranges::find(report.checks, name, &kc::status::DoctorCheck::name);
  REQUIRE(found != report.checks.end());
  return *found;
}

/// Returns a fixed status for every program and records what was run.
class FakeCommandRunner final : public kc::extraction::CommandRunner {
 public:
  explicit FakeCommandRunner(int status) : status_(status) {}
  [[nodiscard]] int run(const std::string_view executable,
                        const std::vector<std::string>&) override {
    programs.emplace_back(executable);
    return status_;
  }
  std::vector<std::string> programs;

 private:
  int status_;
};

/// Answers with a fixed status, or throws as a stopped server would. Models
/// listed in `missing` answer 404, as Ollama does for a model not pulled.
class FakeHttpClient final : public kc::models::HttpClient {
 public:
  explicit FakeHttpClient(long status, bool unreachable = false)
      : status_(status), unreachable_(unreachable) {}
  [[nodiscard]] kc::models::HttpResponse post_json(
      const kc::models::HttpRequest& request) override {
    requests.push_back(request);
    if (unreachable_) throw kc::models::HttpError("connection refused");
    const auto model = nlohmann::json::parse(request.json_body).at("model").get<std::string>();
    if (std::ranges::find(missing, model) != missing.end()) return {404, "{}"};
    return {status_, "{}"};
  }
  /// Model names this request body asked about, in order.
  [[nodiscard]] std::vector<std::string> asked_models() const {
    std::vector<std::string> models;
    for (const auto& request : requests) {
      models.push_back(nlohmann::json::parse(request.json_body).at("model").get<std::string>());
    }
    return models;
  }
  std::vector<std::string> missing;
  std::vector<kc::models::HttpRequest> requests;

 private:
  long status_;
  bool unreachable_;
};

}  // namespace

TEST_CASE("status counts review state from current pages of the latest version only") {
  kc::test::TemporaryDirectory temporary;
  const auto root = initialized_project(temporary);
  const auto notes = root / "incoming" / "notes.txt";
  write_file(notes, "A Markov chain has the Markov property.\n");
  kc::source_import::SourceImporter importer(root);
  const auto imported = importer.import_file(notes);
  kc::extraction::Extractor extractor(root);
  static_cast<void>(extractor.extract(imported.source.source_id));
  const auto version = imported.version.source_version_id.value;

  {
    auto database = open_state(root);
    insert_page(database, version, 2, "ocr_unreviewed", false, true);
    // Native text flagged for review is pending, the same rule compile uses.
    insert_page(database, version, 3, "native", true, true);
    insert_page(database, version, 4, "failed", false, true);
    insert_page(database, version, 5, "reviewed", true, true);
    insert_page(database, version, 6, "blank", true, true);
    // A superseded identity is history and must not be counted.
    insert_page(database, version, 2, "failed", false, false);
  }

  auto status = kc::status::read_project_status(root);
  REQUIRE(status.sources.size() == 1U);
  auto source = status.sources.front();
  CHECK(source.source_id == imported.source.source_id);
  CHECK(source.extraction_status == "completed");
  CHECK(source.page_count == 6U);
  CHECK(source.ready_pages == 2U);
  CHECK(source.pending_review_pages == 2U);
  CHECK(source.failed_pages == 1U);
  CHECK(source.blank_pages == 1U);

  // A new revision has no extraction yet; the old version's pages no longer count.
  write_file(notes, "A Markov chain is memoryless.\n");
  const auto revised = importer.import_file(notes, {.source_id = imported.source.source_id});
  REQUIRE(revised.version_created);
  status = kc::status::read_project_status(root);
  REQUIRE(status.sources.size() == 1U);
  source = status.sources.front();
  CHECK(source.latest_version_id == revised.version.source_version_id);
  CHECK(source.version_count == 2U);
  CHECK_FALSE(source.extraction_status.has_value());
  CHECK(source.page_count == 0U);
  CHECK(source.pending_review_pages == 0U);
}

TEST_CASE("status names the next review step from the exported folder's state") {
  kc::test::TemporaryDirectory temporary;
  const auto root = initialized_project(temporary);
  const auto notes = root / "incoming" / "notes.txt";
  write_file(notes, "A Markov chain has the Markov property.\n");
  const auto imported = kc::source_import::SourceImporter(root).import_file(notes);
  const auto& source_id = imported.source.source_id;
  static_cast<void>(kc::extraction::Extractor(root).extract(source_id));
  const auto source = [&] {
    const auto status = kc::status::read_project_status(root);
    REQUIRE(status.sources.size() == 1U);
    return status.sources.front();
  };
  const auto next = [&] { return kc::status::next_command(source()).value_or(""); };
  CHECK(next() == "kc compile --concept \"TOPIC\" --source " + source_id.value);

  {
    // Hold the page for review, as a handwritten source does.
    auto database = open_state(root);
    database.execute("UPDATE source_pages SET require_review = 1");
    database.execute("UPDATE sources SET handwritten = 1");
  }
  CHECK(next() == "kc review extraction " + source_id.value + " --export-dir DIR");
  CHECK_FALSE(source().review_folder.has_value());

  // After export, a handwritten source goes on to suggestions.
  const auto folder = temporary.path() / "it's review";
  kc::review::ReviewService reviewer(root);
  REQUIRE(reviewer.export_pending_pages(source_id, folder).pages.size() == 1U);
  const auto exported = source().review_folder;
  REQUIRE(exported.has_value());
  CHECK(exported->directory == std::filesystem::absolute(folder).lexically_normal());
  CHECK(exported->pending_pages == 1U);
  CHECK(exported->pages_without_suggestion == 1U);
  // The path is quoted for a shell, apostrophe included.
  const auto quoted = "'" + (std::filesystem::absolute(folder).lexically_normal().parent_path() /
                             "it'\\''s review").string() + "'";
  CHECK(next() == "kc review extraction " + source_id.value + " --suggest-dir " + quoted);

  // Once each page has a suggestion, the next step is to submit.
  auto manifest = kc::test::read_json(folder / "manifest.json");
  manifest["pages"][0]["suggestion"] = {{"model", "fixture"}, {"text_sha256", "0"}};
  write_file(folder / "manifest.json", manifest.dump(2));
  write_file(folder / "page-0001.suggested.txt", "A Markov chain has the Markov property.\n");
  CHECK(source().review_folder->pages_without_suggestion == 0U);
  CHECK(next() == "kc review extraction " + source_id.value + " --submit-dir " + quoted);

  // A folder that was removed is no longer offered.
  const auto moved = temporary.path() / "moved";
  std::filesystem::rename(folder, moved);
  CHECK(next() == "kc review extraction " + source_id.value + " --export-dir DIR");
  std::filesystem::rename(moved, folder);

  // After submitting, nothing waits for review, so compile is next.
  static_cast<void>(reviewer.submit_exported_pages(source_id, folder, true));
  CHECK_FALSE(source().review_folder.has_value());
  CHECK(next() == "kc compile --concept \"TOPIC\" --source " + source_id.value);
}

TEST_CASE("status lists open proposals by title and counts every proposal state") {
  kc::test::TemporaryDirectory temporary;
  const auto root = initialized_project(temporary);
  {
    auto database = open_state(root);
    insert_proposal(database, "pending", "Markov Chains");
    insert_proposal(database, "approved", "Bayes' Rule");
    insert_proposal(database, "rejected", "Rejected Concept");
  }

  const auto status = kc::status::read_project_status(root);
  CHECK(status.sources.empty());
  CHECK(status.articles.empty());
  CHECK(status.proposals.pending == 1U);
  CHECK(status.proposals.approved == 1U);
  CHECK(status.proposals.rejected == 1U);
  CHECK(status.proposals.applied == 0U);
  REQUIRE(status.open_proposals.size() == 2U);
  CHECK(status.open_proposals[0].title == "Markov Chains");
  CHECK(status.open_proposals[1].title == "Bayes' Rule");
  CHECK(status.open_proposals[1].status == kc::domain::ProposalStatus::approved);
}

TEST_CASE("status reports interrupted work without recovering it") {
  kc::test::TemporaryDirectory temporary;
  const auto root = initialized_project(temporary);
  const auto journal = root / ".knowledge-compiler" / "transactions" /
                       (kc::domain::generate_run_id().value + ".json.pending");
  write_file(journal, "{}");

  const auto status = kc::status::read_project_status(root);
  CHECK(status.recovery.interrupted_operations == 1U);
  // Opening state for writing would have deleted the pending journal.
  CHECK(std::filesystem::exists(journal));
}

TEST_CASE("status refuses a directory without a project") {
  kc::test::TemporaryDirectory temporary;
  try {
    static_cast<void>(kc::status::read_project_status(temporary.path()));
    FAIL("expected StatusError");
  } catch (const kc::status::StatusError& error) {
    CHECK(error.kind() == kc::status::StatusErrorKind::invalid_project);
  }
}

TEST_CASE("doctor passes every check when tools and the model are available") {
  kc::test::TemporaryDirectory temporary;
  const auto root = initialized_project(temporary);
  const auto commands = std::make_shared<FakeCommandRunner>(0);
  const auto http = std::make_shared<FakeHttpClient>(200);

  const auto report = kc::status::run_doctor(
      {.project_root = root, .migration_directory = KC_TEST_MIGRATIONS_DIR,
       .probes = {.commands = commands, .http = http}});

  for (const auto* name : {"config", "paths", "sqlite", "schema", "poppler", "ocr", "model",
                           "vision_model", "recovery"}) {
    INFO(name);
    CHECK(find_check(report, name).outcome == kc::status::CheckOutcome::ok);
  }
  // No handwritten sources, so a missing handwriting engine is never a failure.
  CHECK(find_check(report, "handwriting_ocr").outcome != kc::status::CheckOutcome::failed);
  CHECK(report.exit_code() == 0);
  CHECK(commands->programs == std::vector<std::string>{"pdftoppm", "pdftotext", "tesseract"});
  REQUIRE(http->requests.size() == 2U);
  CHECK(http->requests.front().url == "http://127.0.0.1:11434/api/show");
  // The compile model first, then the default suggestion model.
  CHECK(http->asked_models() == std::vector<std::string>{"gemma3:12b", "qwen3.8:27b"});
}

TEST_CASE("doctor warns when the suggestion model is missing and reads it from kc.json") {
  kc::test::TemporaryDirectory temporary;
  const auto root = initialized_project(temporary);
  const auto run = [&](const std::shared_ptr<FakeHttpClient>& http) {
    return kc::status::run_doctor(
        {.project_root = root, .migration_directory = KC_TEST_MIGRATIONS_DIR,
         .probes = {.commands = std::make_shared<FakeCommandRunner>(0), .http = http}});
  };

  SECTION("default model not pulled") {
    const auto http = std::make_shared<FakeHttpClient>(200);
    http->missing = {"qwen3.8:27b"};
    const auto report = run(http);
    const auto& vision = find_check(report, "vision_model");
    CHECK(vision.outcome == kc::status::CheckOutcome::warning);
    CHECK(vision.detail.find("--suggest-dir") != std::string::npos);
    CHECK(vision.hint ==
          "run 'ollama pull qwen3.8:27b', or change providers.llm.ollama.vision_model");
    // Suggestions are optional, so the pipeline still passes.
    CHECK(find_check(report, "model").outcome == kc::status::CheckOutcome::ok);
    CHECK(report.exit_code() == 0);
  }

  SECTION("configured model") {
    auto config = kc::test::read_json(root / "kc.json");
    // New projects record the default, so it is visible and easy to change.
    CHECK(config.at("providers").at("llm").at("ollama").at("vision_model") == "qwen3.8:27b");
    config["providers"]["llm"]["ollama"]["vision_model"] = "llava:13b";
    write_file(root / "kc.json", config.dump(2));
    const auto http = std::make_shared<FakeHttpClient>(200);
    http->missing = {"llava:13b"};
    const auto report = run(http);
    CHECK(http->asked_models() == std::vector<std::string>{"gemma3:12b", "llava:13b"});
    CHECK(find_check(report, "vision_model").hint.find("ollama pull llava:13b") !=
          std::string::npos);
  }

  SECTION("project made before the key existed") {
    auto config = kc::test::read_json(root / "kc.json");
    config["providers"]["llm"]["ollama"].erase("vision_model");
    write_file(root / "kc.json", config.dump(2));
    const auto http = std::make_shared<FakeHttpClient>(200);
    const auto report = run(http);
    CHECK(find_check(report, "config").outcome == kc::status::CheckOutcome::ok);
    CHECK(http->asked_models() == std::vector<std::string>{"gemma3:12b", "qwen3.8:27b"});
  }
}

TEST_CASE("doctor reports missing tools and model with fixes and exits 4") {
  kc::test::TemporaryDirectory temporary;
  const auto root = initialized_project(temporary);

  SECTION("programs missing and model not pulled") {
    const auto report = kc::status::run_doctor(
        {.project_root = root, .migration_directory = KC_TEST_MIGRATIONS_DIR,
         .probes = {.commands = std::make_shared<FakeCommandRunner>(127),
                    .http = std::make_shared<FakeHttpClient>(404)}});
    const auto& poppler = find_check(report, "poppler");
    CHECK(poppler.outcome == kc::status::CheckOutcome::failed);
    CHECK(poppler.detail.find("not found on PATH") != std::string::npos);
    CHECK(find_check(report, "ocr").outcome == kc::status::CheckOutcome::failed);
    const auto& model = find_check(report, "model");
    CHECK(model.outcome == kc::status::CheckOutcome::failed);
    CHECK(model.hint.find("ollama pull gemma3:12b") != std::string::npos);
    // External failures never hide the project checks after them.
    CHECK(find_check(report, "recovery").outcome == kc::status::CheckOutcome::ok);
    CHECK(report.exit_code() == 4);
  }

  SECTION("server not running") {
    const auto report = kc::status::run_doctor(
        {.project_root = root, .migration_directory = KC_TEST_MIGRATIONS_DIR,
         .probes = {.commands = std::make_shared<FakeCommandRunner>(0),
                    .http = std::make_shared<FakeHttpClient>(0, true)}});
    const auto& model = find_check(report, "model");
    CHECK(model.outcome == kc::status::CheckOutcome::failed);
    CHECK(model.detail.find("could not reach Ollama") != std::string::npos);
    // One timeout is enough; the vision model is not asked about as well.
    CHECK(find_check(report, "vision_model").outcome == kc::status::CheckOutcome::skipped);
    CHECK(report.exit_code() == 4);
  }
}

TEST_CASE("doctor flags an outdated schema and interrupted work") {
  kc::test::TemporaryDirectory temporary;
  const auto root = initialized_project(temporary);
  // A build that ships one more migration than this project has applied.
  const auto migrations = temporary.path() / "migrations";
  std::filesystem::copy(KC_TEST_MIGRATIONS_DIR, migrations);
  write_file(migrations / "999_future.sql", "SELECT 1;");
  write_file(root / ".knowledge-compiler" / "transactions" /
                 (kc::domain::generate_run_id().value + ".json.pending"),
             "{}");

  const auto report = kc::status::run_doctor(
      {.project_root = root, .migration_directory = migrations,
       .probes = {.commands = std::make_shared<FakeCommandRunner>(0),
                  .http = std::make_shared<FakeHttpClient>(200)}});
  const auto& schema = find_check(report, "schema");
  CHECK(schema.outcome == kc::status::CheckOutcome::failed);
  CHECK(schema.hint.find("kc init") != std::string::npos);
  // Recovery runs automatically on the next write, so it is only a warning.
  CHECK(find_check(report, "recovery").outcome == kc::status::CheckOutcome::warning);
  CHECK(report.exit_code() == 2);
}

TEST_CASE("doctor still checks tools outside a project") {
  kc::test::TemporaryDirectory temporary;
  const auto commands = std::make_shared<FakeCommandRunner>(0);
  const auto report = kc::status::run_doctor(
      {.project_root = temporary.path(),
       .probes = {.commands = commands, .http = std::make_shared<FakeHttpClient>(200)}});

  CHECK(find_check(report, "config").outcome == kc::status::CheckOutcome::failed);
  for (const auto* name : {"paths", "sqlite", "schema", "recovery"}) {
    INFO(name);
    CHECK(find_check(report, name).outcome == kc::status::CheckOutcome::skipped);
  }
  CHECK(find_check(report, "poppler").outcome == kc::status::CheckOutcome::ok);
  CHECK(find_check(report, "model").outcome == kc::status::CheckOutcome::ok);
  CHECK(report.exit_code() == 2);
}
