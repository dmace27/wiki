// Bulk concept discovery, compile, batch approval, and batch apply, through
// the real compiler, validation, preview, and vault writer with a scripted model.

#include "kc/compiler/compiler.hpp"
#include "kc/extraction/extractor.hpp"
#include "kc/import/source_importer.hpp"
#include "kc/models/language_model.hpp"
#include "kc/review/review_service.hpp"
#include "kc/storage/database.hpp"
#include "kc/storage/project_initializer.hpp"
#include "kc/vault/preview.hpp"
#include "kc/vault/vault_writer.hpp"
#include "../test_support.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

kc::storage::InitOptions init_options(const std::filesystem::path& root) {
  return {.project_root = root, .vault_path = "vault", .migration_directory = KC_TEST_MIGRATIONS_DIR};
}

void write_file(const std::filesystem::path& path, const std::string_view content) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << content;
}

/// Native-text PDF pages, so a source can have several pages without Poppler.
class FakePdfAdapter final : public kc::extraction::PdfAdapter {
 public:
  explicit FakePdfAdapter(std::vector<std::string> pages) : pages_(std::move(pages)) {}
  [[nodiscard]] std::string_view name() const noexcept override { return "fake-poppler"; }
  [[nodiscard]] std::vector<kc::extraction::RenderedPage> render_pages(
      const std::filesystem::path&, const std::filesystem::path& output_directory) override {
    std::vector<kc::extraction::RenderedPage> rendered;
    for (std::size_t index = 0; index < pages_.size(); ++index) {
      const auto number = static_cast<std::uint32_t>(index + 1U);
      const auto image = output_directory / ("rendered-" + std::to_string(number) + ".png");
      write_file(image, "fake PNG page " + std::to_string(number));
      rendered.push_back({number, image});
    }
    return rendered;
  }
  [[nodiscard]] std::optional<std::string> extract_native_text(
      const std::filesystem::path&, const std::uint32_t page_number,
      const std::filesystem::path&) override {
    return pages_.at(page_number - 1U);
  }

 private:
  std::vector<std::string> pages_;
};

class UnusedOcr final : public kc::extraction::OcrProvider {
 public:
  [[nodiscard]] std::string_view name() const noexcept override { return "unused-ocr"; }
  [[nodiscard]] kc::extraction::OcrResult recognize(const std::filesystem::path&) override {
    return {.error_message = "OCR is not used by these tests"};
  }
};

/// Shared between the test and the model it hands to the compiler.
struct Script {
  /// Discovery replies in order; "throw" makes the provider fail.
  std::deque<std::string> discovery_replies;
  std::vector<std::string> discovery_prompts;
  std::vector<std::string> compile_prompts;
  /// Runs inside the next model call, then is cleared: simulates work done
  /// by another process while the model is generating.
  std::function<void()> during_generation;
};

/// Answers discovery from the script, and answers compile with a proposal
/// for the requested target that cites the first evidence excerpt.
class ScriptedModel final : public kc::models::LanguageModel {
 public:
  explicit ScriptedModel(std::shared_ptr<Script> script) : script_(std::move(script)) {}
  [[nodiscard]] std::string_view provider_name() const noexcept override { return "bulk-test"; }
  [[nodiscard]] std::string_view model_name() const noexcept override { return "scripted-v1"; }

  [[nodiscard]] kc::models::LanguageModelResponse generate(
      const kc::models::LanguageModelRequest& request) override {
    if (auto hook = std::exchange(script_->during_generation, {})) hook();
    if (request.system_prompt.find("concept discovery stage") != std::string::npos) {
      script_->discovery_prompts.push_back(request.user_prompt);
      REQUIRE_FALSE(script_->discovery_replies.empty());
      auto reply = script_->discovery_replies.front();
      script_->discovery_replies.pop_front();
      if (reply == "throw") throw kc::models::ModelAdapterError("scripted failure");
      return {reply};
    }
    script_->compile_prompts.push_back(request.user_prompt);
    const auto& prompt = request.user_prompt;
    const auto target_start = prompt.find("Target:\n") + 8U;
    const auto target = nlohmann::json::parse(
        prompt.substr(target_start, prompt.find("\n\nEvidence excerpts:") - target_start));
    nlohmann::json proposal{
        {"schema_version", 1},
        {"operation", target.at("operation")},
        {"article", {{"title", target.at("concept")}, {"slug", target.at("slug")}, {"aliases", nlohmann::json::array()}}},
        {"sections", nlohmann::json::array({{{"key", "working_explanation"},
                                             {"heading", "Explanation"},
                                             {"blocks", nlohmann::json::array({{{"kind", "paragraph"},
                                                                                {"text", "Notes explain this concept."},
                                                                                {"citations", {1}}}})}}})},
        {"related_concepts", nlohmann::json::array()}};
    return {proposal.dump()};
  }

 private:
  std::shared_ptr<Script> script_;
};

std::string discovery_reply(const nlohmann::json& concepts) {
  return nlohmann::json{{"concepts", concepts}}.dump();
}

/// A project with one three-page PDF. Page 3 is held for review.
struct Fixture {
  kc::test::TemporaryDirectory temporary;
  std::filesystem::path root{temporary.path() / "project"};
  kc::domain::SourceId source_id;
  kc::domain::SourceVersionId version_id;
  std::shared_ptr<Script> script{std::make_shared<Script>()};

  Fixture() {
    static_cast<void>(kc::storage::initialize_project(init_options(root)));
    const auto pdf = temporary.path() / "notes.pdf";
    write_file(pdf, "%PDF fake bulk fixture");
    const auto imported = kc::source_import::SourceImporter(root).import_file(pdf);
    source_id = imported.source.source_id;
    version_id = imported.version.source_version_id;
    extract({"Page one defines a Markov chain as a memoryless process.\n",
             "Page two finds the stationary distribution of a chain.\n",
             "Page three is unreviewed and mentions Bayes.\n"});
  }

  void extract(std::vector<std::string> pages) const {
    kc::extraction::Extractor extractor(root, std::make_unique<FakePdfAdapter>(std::move(pages)),
                                        std::make_unique<UnusedOcr>());
    static_cast<void>(extractor.extract(source_id, false, {.page_numbers = {3}}));
  }

  /// Import and extract a new revision whose pages are in a different order,
  /// so the old list's page numbers point at the wrong concepts. Returns the
  /// new version's ID.
  [[nodiscard]] kc::domain::SourceVersionId revise() const {
    const auto pdf = temporary.path() / "notes-revised.pdf";
    write_file(pdf, "%PDF fake bulk fixture, revised");
    const auto revised = kc::source_import::SourceImporter(root).import_file(pdf, {.source_id = source_id});
    extract({"Revised page one now covers the stationary distribution.\n",
             "Revised page two now covers the Markov chain.\n",
             "Revised page three is unreviewed.\n"});
    return revised.version.source_version_id;
  }

  /// Proposals citing any page of `version`.
  [[nodiscard]] int proposals_citing(const kc::domain::SourceVersionId& version) const {
    kc::storage::Database database(root / ".knowledge-compiler/state.sqlite");
    sqlite3_stmt* raw = nullptr;
    REQUIRE(sqlite3_prepare_v2(database.native_handle(),
                               "SELECT COUNT(DISTINCT c.proposal_id) FROM proposal_citations c "
                               "JOIN source_pages p ON p.page_id = c.page_id WHERE p.source_version_id = ?",
                               -1, &raw, nullptr) == SQLITE_OK);
    sqlite3_bind_text(raw, 1, version.value.c_str(), -1, SQLITE_TRANSIENT);
    REQUIRE(sqlite3_step(raw) == SQLITE_ROW);
    const auto count = sqlite3_column_int(raw, 0);
    sqlite3_finalize(raw);
    return count;
  }

  [[nodiscard]] kc::compiler::Compiler compiler() const {
    return kc::compiler::Compiler(root, std::make_unique<ScriptedModel>(script));
  }
};

std::string proposal_status(const std::filesystem::path& root, const kc::domain::ProposalId& id) {
  for (const auto& summary : kc::review::ReviewService(root).list_proposals()) {
    if (summary.proposal_id == id) return std::string(kc::domain::to_string(summary.status));
  }
  return "missing";
}

}  // namespace

TEST_CASE("concept discovery merges model titles by identity and resolves project state", "[bulk]") {
  Fixture fixture;
  auto compiler = fixture.compiler();

  // Give the project an applied article and an open proposal first.
  const auto applied = compiler.compile({.concept_title = "Stationary Distribution",
                                         .source_ids = {fixture.source_id}});
  kc::vault::VaultWriter writer(fixture.root);
  kc::test::approve_preview(writer, applied.proposal_id);
  static_cast<void>(writer.apply(applied.proposal_id));
  const auto open = compiler.compile({.concept_title = "Markov Chains", .source_ids = {fixture.source_id}});

  fixture.script->discovery_replies.push_back(discovery_reply({
      {{"title", "Markov Chains"}, {"pages", {1}}},
      {{"title", "markov   chains"}, {"pages", {2, 1}}},
      {{"title", "stationary distribution"}, {"pages", {2}}},
      {{"title", "Memoryless Property"}, {"pages", {1}}},
      {{"title", "P(A|B)"}, {"pages", {1}}},
      {{"title", "A-B"}, {"pages", {1}}},
      {{"title", "A B"}, {"pages", {2}}},
  }));
  std::vector<kc::compiler::DiscoveryWindow> reported;
  const auto result = compiler.discover_concepts(
      fixture.source_id, [&](const auto& window) { reported.push_back(window); });

  REQUIRE(result.complete());
  REQUIRE(reported.size() == 1U);
  CHECK(reported.front().pages == std::vector<std::uint32_t>{1, 2});
  CHECK(result.eligible_page_count == 2U);
  CHECK(result.pending_review_pages == std::vector<std::uint32_t>{3});
  // Unreviewed text never reaches the model, and known titles are offered.
  REQUIRE(fixture.script->discovery_prompts.size() == 1U);
  const auto& prompt = fixture.script->discovery_prompts.front();
  CHECK(prompt.find("unreviewed and mentions Bayes") == std::string::npos);
  CHECK(prompt.find("\"Stationary Distribution\"") != std::string::npos);

  REQUIRE(result.concepts.size() == 4U);
  CHECK(result.concepts[0].title == "Markov Chains");
  CHECK(result.concepts[0].pages == std::vector<std::uint32_t>{1, 2});
  CHECK(result.concepts[0].action == kc::compiler::ConceptAction::already_open);
  CHECK(result.concepts[0].open_proposal_id == open.proposal_id);
  CHECK(result.concepts[1].title == "Stationary Distribution");
  CHECK(result.concepts[1].action == kc::compiler::ConceptAction::update);
  CHECK(result.concepts[1].article_id.has_value());
  CHECK(result.concepts[2].title == "Memoryless Property");
  CHECK(result.concepts[2].action == kc::compiler::ConceptAction::create);
  CHECK(result.concepts[3].title == "A-B");
  REQUIRE(result.skipped.size() == 2U);
  CHECK(result.skipped[0].title == "P(A|B)");
  CHECK(result.skipped[1].title == "A B");
  CHECK(result.skipped[1].reason.find("collides") != std::string::npos);

  // The audit row uses the discovery prompt version; nothing else changed.
  kc::storage::Database database(fixture.root / ".knowledge-compiler/state.sqlite");
  sqlite3_stmt* raw = nullptr;
  REQUIRE(sqlite3_prepare_v2(database.native_handle(),
                             "SELECT COUNT(*) FROM model_runs WHERE prompt_version = 'concept-discovery-v1' "
                             "AND status = 'completed'",
                             -1, &raw, nullptr) == SQLITE_OK);
  REQUIRE(sqlite3_step(raw) == SQLITE_ROW);
  CHECK(sqlite3_column_int(raw, 0) == 1);
  sqlite3_finalize(raw);
  CHECK(kc::review::ReviewService(fixture.root).list_proposals(kc::domain::ProposalStatus::pending).size() == 1U);
}

TEST_CASE("failed or invalid discovery windows are reported without stopping others", "[bulk]") {
  Fixture fixture;
  auto compiler = fixture.compiler();
  fixture.script->discovery_replies.push_back("throw");
  // Force one window per page with a pure helper check, then run real discovery.
  const auto windows = kc::compiler::discovery_windows(
      {{1, std::string(10, 'a')}, {2, std::string(10, 'b')}, {3, std::string(10, 'c')}}, 15U);
  CHECK(windows.size() == 3U);

  const auto result = compiler.discover_concepts(fixture.source_id);
  REQUIRE(result.windows.size() == 1U);
  CHECK_FALSE(result.complete());
  CHECK(result.windows.front().status == kc::domain::ModelRunStatus::failed);
  CHECK(result.concepts.empty());

  fixture.script->discovery_replies.push_back(
      discovery_reply({{{"title", "Markov Chains"}, {"pages", {7}}}}));
  const auto invalid = compiler.discover_concepts(fixture.source_id);
  CHECK(invalid.windows.front().status == kc::domain::ModelRunStatus::invalid_response);
  CHECK(invalid.concepts.empty());
}

TEST_CASE("bulk compile uses each concept's pages, skips open work, and can be rerun", "[bulk]") {
  Fixture fixture;
  auto compiler = fixture.compiler();
  const std::vector<kc::compiler::ConceptCandidate> concepts{
      {"Markov Chains", {1}}, {"CON", {1}}, {"Limiting Behavior", {2}}};
  const auto version = fixture.version_id;

  const auto items = compiler.compile_concepts(fixture.source_id, concepts, version);
  REQUIRE(items.size() == 3U);
  CHECK(items[0].outcome == kc::compiler::BulkCompileOutcome::proposed);
  CHECK(items[1].outcome == kc::compiler::BulkCompileOutcome::failed);
  CHECK(items[1].error_kind == kc::compiler::CompilerErrorKind::invalid_concept);
  // "Limiting Behavior" has no lexical match on page 2, but discovery chose it.
  CHECK(items[2].outcome == kc::compiler::BulkCompileOutcome::proposed);
  CHECK(items[2].result->selected_page_count == 1U);
  REQUIRE(fixture.script->compile_prompts.size() == 2U);
  CHECK(fixture.script->compile_prompts[0].find("Page one") != std::string::npos);
  CHECK(fixture.script->compile_prompts[0].find("Page two") == std::string::npos);
  CHECK(fixture.script->compile_prompts[1].find("Page two") != std::string::npos);
  CHECK(fixture.script->compile_prompts[1].find("Page one") == std::string::npos);

  const auto rerun = compiler.compile_concepts(fixture.source_id, {concepts[0], concepts[2]}, version);
  CHECK(rerun[0].outcome == kc::compiler::BulkCompileOutcome::already_open);
  CHECK(rerun[0].open_proposal_id == items[0].result->proposal_id);
  CHECK(rerun[1].outcome == kc::compiler::BulkCompileOutcome::already_open);
  CHECK(fixture.script->compile_prompts.size() == 2U);

  // A list made from another source version is refused before any model call.
  CHECK_THROWS_AS(compiler.compile_concepts(fixture.source_id, concepts,
                                            kc::domain::SourceVersionId{"ver_stale"}),
                  kc::compiler::CompilerError);
  CHECK(fixture.script->compile_prompts.size() == 2U);
}

TEST_CASE("model failures stop bulk compile from waiting on every concept", "[bulk]") {
  Fixture fixture;
  // A model service that always fails, as when Ollama is not running.
  class DownModel final : public kc::models::LanguageModel {
   public:
    [[nodiscard]] std::string_view provider_name() const noexcept override { return "down"; }
    [[nodiscard]] std::string_view model_name() const noexcept override { return "down-v1"; }
    [[nodiscard]] kc::models::LanguageModelResponse generate(const kc::models::LanguageModelRequest&) override {
      ++calls;
      throw kc::models::ModelAdapterError("service down");
    }
    int calls{0};
  };
  auto model = std::make_unique<DownModel>();
  auto* observer = model.get();
  kc::compiler::Compiler compiler(fixture.root, std::move(model));
  const auto items = compiler.compile_concepts(
      fixture.source_id, {{"Markov Chains", {1}}, {"Limiting Behavior", {2}}, {"Memoryless Property", {1}}});
  CHECK(items[0].outcome == kc::compiler::BulkCompileOutcome::failed);
  CHECK(items[1].outcome == kc::compiler::BulkCompileOutcome::failed);
  CHECK(items[2].outcome == kc::compiler::BulkCompileOutcome::not_attempted);
  CHECK(observer->calls == 2);
}

TEST_CASE("batch approval binds the exact set of previews and approves all or nothing", "[bulk]") {
  Fixture fixture;
  auto compiler = fixture.compiler();
  const auto items = compiler.compile_concepts(
      fixture.source_id, {{"Markov Chains", {1}}, {"Limiting Behavior", {2}}});
  const auto first = items[0].result->proposal_id;
  const auto second = items[1].result->proposal_id;

  kc::vault::PreviewService previews(fixture.root);
  const auto batch = previews.preview_pending();
  REQUIRE(batch.proposals.size() == 2U);
  CHECK(batch.excluded.empty());
  CHECK(batch.token == kc::vault::batch_token(batch.proposals));
  // Preview changes nothing.
  CHECK(proposal_status(fixture.root, first) == "pending");

  kc::vault::VaultWriter writer(fixture.root);
  CHECK_THROWS_AS(writer.approve_pending(""), kc::vault::VaultError);
  CHECK_THROWS_AS(writer.approve_pending(std::string(64, '0')), kc::vault::VaultError);

  // A proposal added after review changes the batch, so nothing is approved.
  const auto late = compiler.compile({.concept_title = "Memoryless Property",
                                      .source_ids = {fixture.source_id},
                                      .page_numbers = {1}});
  try {
    static_cast<void>(writer.approve_pending(batch.token));
    FAIL("a changed batch must not be approved");
  } catch (const kc::vault::VaultError& error) {
    CHECK(error.kind() == kc::vault::VaultErrorKind::validation_failed);
  }
  CHECK(proposal_status(fixture.root, first) == "pending");
  CHECK(proposal_status(fixture.root, late.proposal_id) == "pending");

  // Rejecting it restores exactly the reviewed batch, and its token works again.
  kc::review::ReviewService(fixture.root).reject_proposal(late.proposal_id);
  CHECK(previews.preview_pending().token == batch.token);
  const auto approved = writer.approve_pending(batch.token);
  CHECK(approved == std::vector<kc::domain::ProposalId>{first, second});
  // Each proposal records its own preview token, as single approval does.
  CHECK(writer.preview(first).matches_approval == true);
  CHECK(writer.preview(second).matches_approval == true);
  CHECK_THROWS_AS(writer.approve_pending(batch.token), kc::vault::VaultError);

  const auto applied = writer.apply_approved();
  REQUIRE(applied.size() == 2U);
  for (const auto& item : applied) {
    CHECK(item.outcome == kc::vault::BatchApplyOutcome::applied);
    CHECK(std::filesystem::is_regular_file(fixture.root / item.result->vault_path));
  }
  CHECK(proposal_status(fixture.root, second) == "applied");
  CHECK(writer.apply_approved().empty());
}

TEST_CASE("batches exclude collisions and batch apply stops at the first failure", "[bulk]") {
  Fixture fixture;
  auto compiler = fixture.compiler();
  const auto items = compiler.compile_concepts(
      fixture.source_id, {{"Markov Chains", {1}}, {"Limiting Behavior", {2}}});
  const auto first = items[0].result->proposal_id;
  const auto second = items[1].result->proposal_id;
  const auto first_path = fixture.root / "vault" / "Markov Chains.md";

  // An untracked file at a destination is never replaced by a batch.
  write_file(first_path, "my own notes\n");
  kc::vault::VaultWriter writer(fixture.root);
  auto batch = kc::vault::PreviewService(fixture.root).preview_pending();
  REQUIRE(batch.proposals.size() == 1U);
  CHECK(batch.proposals.front().proposal_id == second);
  REQUIRE(batch.excluded.size() == 1U);
  CHECK(batch.excluded.front().proposal_id == first);
  CHECK(batch.excluded.front().untracked_collision);
  std::filesystem::remove(first_path);

  batch = kc::vault::PreviewService(fixture.root).preview_pending();
  REQUIRE(batch.proposals.size() == 2U);
  REQUIRE(writer.approve_pending(batch.token).size() == 2U);

  // A file that appears after approval stops the batch before anything is written.
  write_file(first_path, "my own notes\n");
  const auto stopped = writer.apply_approved();
  REQUIRE(stopped.size() == 2U);
  CHECK(stopped[0].outcome == kc::vault::BatchApplyOutcome::failed);
  CHECK(stopped[1].outcome == kc::vault::BatchApplyOutcome::not_attempted);
  CHECK(proposal_status(fixture.root, second) == "approved");
  CHECK_FALSE(std::filesystem::exists(fixture.root / "vault" / "Limiting Behavior.md"));
  {
    std::ifstream input(first_path);
    std::string content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    CHECK(content == "my own notes\n");
  }

  // Once the user moves their file, rerunning applies the rest.
  std::filesystem::remove(first_path);
  const auto resumed = writer.apply_approved();
  REQUIRE(resumed.size() == 2U);
  CHECK(resumed[0].outcome == kc::vault::BatchApplyOutcome::applied);
  CHECK(resumed[1].outcome == kc::vault::BatchApplyOutcome::applied);
}

TEST_CASE("a revision imported between batch items stops the batch without using it", "[bulk]") {
  Fixture fixture;
  auto compiler = fixture.compiler();
  std::optional<kc::domain::SourceVersionId> revised;
  const auto items = compiler.compile_concepts(
      fixture.source_id,
      {{"Markov Chains", {1}}, {"Stationary Distribution", {2}}, {"Limiting Behavior", {2}}},
      fixture.version_id, [&](const kc::compiler::BulkCompileItem& item) {
        // Another process revises the notes right after the first concept.
        if (!revised && item.outcome == kc::compiler::BulkCompileOutcome::proposed) {
          revised = fixture.revise();
        }
      });
  REQUIRE(revised);
  REQUIRE(items.size() == 3U);
  CHECK(items[0].outcome == kc::compiler::BulkCompileOutcome::proposed);
  CHECK(items[1].outcome == kc::compiler::BulkCompileOutcome::failed);
  CHECK(items[1].error_kind == kc::compiler::CompilerErrorKind::invalid_state);
  CHECK(items[1].error.find("kc concepts") != std::string::npos);
  CHECK(items[1].error.find(revised->value) != std::string::npos);
  CHECK(items[2].outcome == kc::compiler::BulkCompileOutcome::not_attempted);
  // Only the first concept reached the model, and nothing cites the revision.
  CHECK(fixture.script->compile_prompts.size() == 1U);
  CHECK(fixture.proposals_citing(*revised) == 0);
  CHECK(fixture.proposals_citing(fixture.version_id) == 1);
  CHECK(kc::review::ReviewService(fixture.root).list_proposals().size() == 1U);

  // Rerunning the old list is refused before any model call.
  try {
    static_cast<void>(compiler.compile_concepts(fixture.source_id, {{"Limiting Behavior", {2}}},
                                                fixture.version_id));
    FAIL("a stale list must be refused");
  } catch (const kc::compiler::CompilerError& error) {
    CHECK(error.kind() == kc::compiler::CompilerErrorKind::invalid_state);
  }
  CHECK(fixture.script->compile_prompts.size() == 1U);
}

TEST_CASE("a revision imported while the model generates publishes no proposal", "[bulk]") {
  Fixture fixture;
  auto compiler = fixture.compiler();
  std::optional<kc::domain::SourceVersionId> revised;
  fixture.script->during_generation = [&] { revised = fixture.revise(); };
  const auto items = compiler.compile_concepts(
      fixture.source_id, {{"Markov Chains", {1}}, {"Limiting Behavior", {2}}}, fixture.version_id);
  REQUIRE(revised);
  CHECK(items[0].outcome == kc::compiler::BulkCompileOutcome::failed);
  CHECK(items[0].error_kind == kc::compiler::CompilerErrorKind::invalid_state);
  CHECK(items[1].outcome == kc::compiler::BulkCompileOutcome::not_attempted);
  CHECK(fixture.proposals_citing(*revised) == 0);
  CHECK(kc::review::ReviewService(fixture.root).list_proposals().empty());
}

TEST_CASE("a single pinned compile refuses another version's pages", "[bulk]") {
  Fixture fixture;
  auto compiler = fixture.compiler();
  const auto revised = fixture.revise();
  CHECK_THROWS_AS(compiler.select_evidence({.concept_title = "Markov Chains",
                                            .source_ids = {fixture.source_id},
                                            .page_numbers = {1},
                                            .source_version_id = fixture.version_id}),
                  kc::compiler::CompilerError);
  const auto pages = compiler.select_evidence({.concept_title = "Markov Chains",
                                               .source_ids = {fixture.source_id},
                                               .page_numbers = {2},
                                               .source_version_id = revised});
  REQUIRE(pages.size() == 1U);
  CHECK(pages.front().source_version_id == revised);
}

TEST_CASE("discovery never reports one version's pages under another version", "[bulk]") {
  Fixture fixture;
  auto compiler = fixture.compiler();
  fixture.script->discovery_replies.push_back(
      discovery_reply({{{"title", "Markov Chains"}, {"pages", {1}}}}));
  fixture.script->during_generation = [&] { static_cast<void>(fixture.revise()); };
  try {
    static_cast<void>(compiler.discover_concepts(fixture.source_id));
    FAIL("discovery across a revision must fail");
  } catch (const kc::compiler::CompilerError& error) {
    CHECK(error.kind() == kc::compiler::CompilerErrorKind::invalid_state);
  }
  // Discovering again reads and names the new version consistently.
  fixture.script->discovery_replies.push_back(
      discovery_reply({{{"title", "Markov Chains"}, {"pages", {2}}}}));
  const auto result = compiler.discover_concepts(fixture.source_id);
  CHECK(result.source_version_id != fixture.version_id);
  CHECK(fixture.script->discovery_prompts.back().find("Revised page two") != std::string::npos);
}
