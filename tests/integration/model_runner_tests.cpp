#include "kc/domain/json.hpp"
#include "kc/models/model_runner.hpp"
#include "kc/models/page_transcription.hpp"
#include "kc/storage/database.hpp"
#include "kc/storage/project_initializer.hpp"
#include "../test_support.hpp"
#include "../contract_cases.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>

namespace {

kc::storage::InitOptions init_options(const std::filesystem::path& root) {
  return {
      .project_root = root,
      .vault_path = "vault",
      .migration_directory = KC_TEST_MIGRATIONS_DIR};
}

/// Configure non-default values so the test proves ModelRunner reads kc.json
/// instead of silently using constants from the C++ adapter.
void configure_test_ollama(const std::filesystem::path& project_root) {
  const auto path = project_root / "kc.json";
  auto config = kc::test::read_json(path);
  config["providers"]["llm"]["ollama"]["base_url"] =
      "http://127.0.0.1:14567/";
  config["providers"]["llm"]["ollama"]["model"] = "fixture-gemma:1b";
  config["providers"]["llm"]["ollama"]["timeout_seconds"] = 17;
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << config.dump(2) << '\n';
}

kc::domain::ExtractedPage evidence_page() {
  const auto parsed = kc::domain::parse_extracted_page(
      kc::test::read_json(
          std::filesystem::path(KC_TEST_FIXTURES_DIR) /
          "extracted-page.valid.json"));
  REQUIRE(parsed.valid());
  return *parsed.value;
}

kc::models::ProposalGenerationRequest generation_request() {
  return {
      .concept_title = "Markov Chains",
      .operation = kc::domain::ProposalOperation::create_article,
      .pages = {evidence_page()}};
}

nlohmann::json valid_proposal() {
  auto proposal = kc::test::read_json(
      std::filesystem::path(KC_TEST_FIXTURES_DIR) /
      "article-proposal.valid.json");
  proposal["sections"][0]["blocks"][0]["citations"] = {1};
  proposal["related_concepts"][0]["citations"] = {1};
  return proposal;
}

kc::models::HttpResponse ollama_envelope(
    const std::string& model_content) {
  return {
      .status_code = 200,
      .body = nlohmann::json{
          {"model", "fixture-gemma:1b"},
          {"message",
           {{"role", "assistant"}, {"content", model_content}}},
          {"done", true}}
                  .dump()};
}

class RecordingHttpClient final : public kc::models::HttpClient {
 public:
  [[nodiscard]] kc::models::HttpResponse post_json(
      const kc::models::HttpRequest& request) override {
    last_request = request;
    ++calls;
    return next_response;
  }

  kc::models::HttpRequest last_request;
  kc::models::HttpResponse next_response;
  std::size_t calls{0};
};

}  // namespace

TEST_CASE("Ollama settings, schema prompt, and completed runs are audited") {
  kc::test::TemporaryDirectory temporary;
  const auto project_root = temporary.path() / "project";
  const auto initialized =
      kc::storage::initialize_project(init_options(project_root));
  configure_test_ollama(project_root);

  auto http = std::make_shared<RecordingHttpClient>();
  http->next_response = ollama_envelope(valid_proposal().dump());
  kc::models::ModelRunner runner(project_root, http);

  const auto result = runner.generate_concept(generation_request());

  CHECK(result.status == kc::domain::ModelRunStatus::completed);
  REQUIRE(result.proposal.has_value());
  CHECK(result.proposal->article.title == "Markov Chains");
  CHECK(http->calls == 1);
  CHECK(http->last_request.url == "http://127.0.0.1:14567/api/chat");
  CHECK(http->last_request.timeout_seconds == 17);

  const auto request_body =
      nlohmann::json::parse(http->last_request.json_body);
  CHECK(request_body.at("model") == "fixture-gemma:1b");
  CHECK(request_body.at("stream") == false);
  CHECK(request_body.at("options").at("temperature") == 0);
  CHECK(request_body.at("format").at("additionalProperties") == false);
  CHECK(request_body.at("format").contains("$defs"));
  CHECK(request_body.at("format").at("$defs").at("citation").at("type") == "integer");
  REQUIRE(request_body.at("messages").size() == 2);
  CHECK(request_body.at("messages")[0].at("role") == "system");
  CHECK(request_body.at("messages")[1].at("content")
            .get<std::string>()
            .find("A Markov chain has the Markov property.") != std::string::npos);

  kc::storage::Database database(initialized.state_path);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM model_runs") == 1);
  CHECK(database.scalar_text("SELECT provider FROM model_runs") == "ollama");
  CHECK(database.scalar_text("SELECT model FROM model_runs") ==
        "fixture-gemma:1b");
  CHECK(database.scalar_text("SELECT prompt_version FROM model_runs") ==
        "concept-v4");
  CHECK(database.scalar_text("SELECT status FROM model_runs") == "completed");
  CHECK(database.scalar_text("SELECT request_sha256 FROM model_runs").size() ==
        64);
  CHECK(nlohmann::json::parse(
            database.scalar_text("SELECT response_json FROM model_runs")) ==
        nlohmann::json(*result.proposal));
  CHECK(database.scalar_integer(
            "SELECT COUNT(*) FROM model_runs WHERE error_message IS NULL") ==
        1);

  // Part 1C records a validated model run only. Proposal creation and vault
  // writes are intentionally reserved for later compiler/writer stages.
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM proposals") == 0);
  CHECK(std::filesystem::is_empty(project_root / "vault"));
}

TEST_CASE("evidence selectors resolve repeated UTF-8 excerpts at their original byte positions") {
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  static_cast<void>(kc::storage::initialize_project(init_options(root)));

  auto request = generation_request();
  auto second = request.pages.front();
  second.page_id.value = "pg_01J11111111111111111111111";
  const std::string quote = "π ≈ 3.14";
  second.text = "é\r\n\r\n  " + quote + "\r\n\r\n  " + quote;
  request.pages.push_back(second);
  auto draft = valid_proposal();
  draft["sections"][0]["blocks"][0]["citations"] = {4};
  draft["related_concepts"][0]["citations"] = {3};
  auto http = std::make_shared<RecordingHttpClient>();
  http->next_response = ollama_envelope(draft.dump());
  kc::models::ModelRunner runner(root, http);
  const auto result = runner.generate_concept(request);
  REQUIRE(result.proposal);
  const auto& last = result.proposal->sections.front().blocks.front().citations.front();
  const auto& first = result.proposal->related_concepts.front().citations.front();
  CHECK(last.page_id == second.page_id);
  CHECK(last.start_char == second.text.rfind(quote));
  CHECK(last.end_char == second.text.size());
  CHECK(last.quote == quote);
  CHECK(first.page_id == second.page_id);
  CHECK(first.start_char == second.text.find(quote));
  CHECK(first.end_char == first.start_char + quote.size());
  CHECK(first.quote == quote);
}

TEST_CASE("evidence IDs repeated in prose are removed without touching other brackets") {
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));

  // Blank lines separate the page into excerpts 1 to 4. Blocks cite 1 to 3.
  auto request = generation_request();
  request.pages.front().text = "First.\n\nSecond.\n\nThird.\n\nFourth.";

  struct Case { std::string text, expected; };
  const auto example = GENERATE(
      // Markers, mostly from recorded gemma3:12b replies.
      Case{"P(B) must be greater than zero [1]. This holds [2].",
           "P(B) must be greater than zero. This holds."},
      Case{"known as Bayes' Law [1, 2], provides", "known as Bayes' Law, provides"},
      Case{"dioxide, and water. [2] This process", "dioxide, and water. This process"},
      Case{"is red [2].  The probability is 1/4 [2]", "is red.  The probability is 1/4"},
      Case{"P(A|B) ≠ P(B|A) [1][2].", "P(A|B) ≠ P(B|A)."},
      Case{"for each Aₙ [1], [3].", "for each Aₙ."},
      Case{"where $x$ is known [3]", "where $x$ is known"},
      // Math, indices, and brackets the sentence needs.
      Case{"X is uniform on [1, 2].", "X is uniform on [1, 2]."},
      Case{"where x ∈ [1, 2].", "where x ∈ [1, 2]."},
      Case{"the vector v = [1, 2, 3].", "the vector v = [1, 2, 3]."},
      Case{"the first item a[1].", "the first item a[1]."},
      Case{"for t in the interval [1, 3), stop", "for t in the interval [1, 3), stop"},
      Case{"as shown in [1].", "as shown in [1]."},
      Case{"[1] is a list.", "[1] is a list."},
      // IDs the block does not cite, and numbers too long to be IDs.
      Case{"probability zero [4].", "probability zero [4]."},
      Case{"probability zero [1, 4].", "probability zero [1, 4]."},
      Case{"the year [99999999999999999999].", "the year [99999999999999999999]."});
  CAPTURE(example.text);

  auto draft = valid_proposal();
  draft["sections"][0]["blocks"][0]["text"] = example.text;
  draft["sections"][0]["blocks"][0]["citations"] = {1, 2, 3};
  draft["related_concepts"][0]["reason"] = example.text;
  draft["related_concepts"][0]["citations"] = {1, 2, 3};
  auto http = std::make_shared<RecordingHttpClient>();
  http->next_response = ollama_envelope(draft.dump());
  kc::models::ModelRunner runner(root, http);
  const auto result = runner.generate_concept(request);

  REQUIRE(result.proposal);
  const auto& block = result.proposal->sections.front().blocks.front();
  CHECK(block.text == example.expected);
  CHECK(block.citations.size() == 3);
  CHECK(result.proposal->related_concepts.front().reason == example.expected);

  // The stored run matches the proposal, so review never sees the markers.
  kc::storage::Database database(initialized.state_path);
  CHECK(nlohmann::json::parse(database.scalar_text("SELECT response_json FROM model_runs")) ==
        nlohmann::json(*result.proposal));
}

TEST_CASE("LaTeX commands swallowed by single-backslash JSON escapes are restored") {
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  static_cast<void>(kc::storage::initialize_project(init_options(root)));

  struct Case { std::string text, expected; };
  const auto example = GENERATE(
      // What the model meant as \frac, \binom, \theta, \neq, and \right.
      Case{"So $P = \frac{1}{2}$ and $\binom{n}{k}$.",
           "So $P = \\frac{1}{2}$ and $\\binom{n}{k}$."},
      Case{"Angle $\theta \neq \right)$ here.", "Angle $\\theta \\neq \\right)$ here."},
      // Outside math, tabs and line breaks stay whitespace.
      Case{"First line.\nSecond line.", "First line.\nSecond line."},
      Case{"Costs \\$5.\tThen $x$.", "Costs \\$5.\tThen $x$."});
  CAPTURE(example.text);

  auto draft = valid_proposal();
  draft["sections"][0]["blocks"][0]["text"] = example.text;
  auto http = std::make_shared<RecordingHttpClient>();
  http->next_response = ollama_envelope(draft.dump());
  kc::models::ModelRunner runner(root, http);
  const auto result = runner.generate_concept(generation_request());

  REQUIRE(result.proposal);
  CHECK(result.proposal->sections.front().blocks.front().text == example.expected);
}

TEST_CASE("invalid JSON is redacted and cannot create a proposal") {
  kc::test::TemporaryDirectory temporary;
  const auto project_root = temporary.path() / "project";
  const auto initialized =
      kc::storage::initialize_project(init_options(project_root));
  auto http = std::make_shared<RecordingHttpClient>();
  constexpr std::string_view secret_response =
      "not-json Authorization: Bearer should-not-be-stored";
  http->next_response = ollama_envelope(std::string(secret_response));
  kc::models::ModelRunner runner(project_root, http);

  const auto result = runner.generate_concept(generation_request());

  CHECK(result.status == kc::domain::ModelRunStatus::invalid_response);
  CHECK_FALSE(result.proposal.has_value());
  kc::storage::Database database(initialized.state_path);
  CHECK(database.scalar_text("SELECT status FROM model_runs") ==
        "invalid_response");
  const auto diagnostic =
      database.scalar_text("SELECT response_json FROM model_runs");
  CHECK(diagnostic.find(secret_response) == std::string::npos);
  const auto parsed_diagnostic = nlohmann::json::parse(diagnostic);
  CHECK(parsed_diagnostic.at("redacted") == true);
  CHECK(parsed_diagnostic.at("response_sha256").get<std::string>().size() == 64);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM proposals") == 0);
}

TEST_CASE("model runner accepts a non-mathematical concept target") {
  kc::test::TemporaryDirectory temporary;
  const auto project_root = temporary.path() / "project";
  static_cast<void>(
      kc::storage::initialize_project(init_options(project_root)));

  auto proposal = valid_proposal();
  proposal["article"]["title"] = "Photosynthesis";
  proposal["article"]["slug"] = "photosynthesis";
  auto request = generation_request();
  request.concept_title = "Photosynthesis";

  auto http = std::make_shared<RecordingHttpClient>();
  http->next_response = ollama_envelope(proposal.dump());
  kc::models::ModelRunner runner(project_root, http);
  const auto result = runner.generate_concept(request);

  CHECK(result.status == kc::domain::ModelRunStatus::completed);
  REQUIRE(result.proposal.has_value());
  CHECK(result.proposal->article.title == "Photosynthesis");
  const auto body = nlohmann::json::parse(http->last_request.json_body);
  const auto prompt = body.at("messages")[1].at("content").get<std::string>();
  CHECK(prompt.find("Photosynthesis") != std::string::npos);
  CHECK(prompt.find("\"slug\": \"photosynthesis\"") !=
        std::string::npos);
}

TEST_CASE("invalid citations become invalid_response with no proposal") {
  kc::test::TemporaryDirectory temporary;
  const auto project_root = temporary.path() / "project";
  const auto initialized =
      kc::storage::initialize_project(init_options(project_root));
  auto invalid = valid_proposal();
  // ID 1 is the only supplied excerpt. Reject coercion, foreign IDs, and
  // attempts to supply an already-expanded citation at the model boundary.
  const auto selector = GENERATE("0", "-1", "2", "1.0", "true", "\"1\"", "{}");
  invalid["sections"][0]["blocks"][0]["citations"][0] = nlohmann::json::parse(selector);
  auto http = std::make_shared<RecordingHttpClient>();
  http->next_response = ollama_envelope(invalid.dump());
  kc::models::ModelRunner runner(project_root, http);

  const auto result = runner.generate_concept(generation_request());

  CHECK(result.status == kc::domain::ModelRunStatus::invalid_response);
  CHECK_FALSE(result.proposal.has_value());
  REQUIRE_FALSE(result.issues.empty());
  kc::storage::Database database(initialized.state_path);
  CHECK(database.scalar_text("SELECT status FROM model_runs") ==
        "invalid_response");
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM proposals") == 0);
  CHECK(std::filesystem::is_empty(project_root / "vault"));
}

TEST_CASE("HTTP failures store only a fixed redacted diagnostic") {
  kc::test::TemporaryDirectory temporary;
  const auto project_root = temporary.path() / "project";
  const auto initialized =
      kc::storage::initialize_project(init_options(project_root));
  auto http = std::make_shared<RecordingHttpClient>();
  http->next_response = {
      .status_code = 500,
      .body = R"({"error":"Bearer highly-sensitive-token"})"};
  kc::models::ModelRunner runner(project_root, http);

  const auto result = runner.generate_concept(generation_request());

  CHECK(result.status == kc::domain::ModelRunStatus::failed);
  CHECK_FALSE(result.proposal.has_value());
  kc::storage::Database database(initialized.state_path);
  CHECK(database.scalar_text("SELECT status FROM model_runs") == "failed");
  CHECK(database.scalar_text("SELECT error_message FROM model_runs") ==
        "local model request failed");
  CHECK(database.scalar_integer(
            "SELECT COUNT(*) FROM model_runs WHERE response_json IS NULL") ==
        1);
  const auto persisted = database.scalar_text(
      "SELECT provider || model || prompt_version || error_message "
      "FROM model_runs");
  CHECK(persisted.find("highly-sensitive-token") == std::string::npos);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM proposals") == 0);
}

TEST_CASE("common invalid contract fixtures remain redacted invalid model responses") {
  kc::test::TemporaryDirectory temporary;
  const auto root = temporary.path() / "project";
  const auto initialized = kc::storage::initialize_project(init_options(root));
  auto http = std::make_shared<RecordingHttpClient>();
  kc::models::ModelRunner runner(root, http);
  std::size_t invalid_count = 0;
  for (const auto& fixture : kc::test::contract_cases()) {
    if (kc::test::case_contract(fixture) != kc::domain::JsonContract::article_proposal ||
        fixture.at("runtime_valid").get<bool>()) {
      continue;
    }
    CAPTURE(fixture.at("name"));
    http->next_response = ollama_envelope(kc::test::model_case_document(fixture).dump());
    const auto result = runner.generate_concept(generation_request());
    CHECK(result.status == kc::domain::ModelRunStatus::invalid_response);
    CHECK_FALSE(result.proposal);
    CHECK_FALSE(result.issues.empty());
    ++invalid_count;
  }
  kc::storage::Database database(initialized.state_path);
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM model_runs WHERE status = 'invalid_response'") ==
        static_cast<std::int64_t>(invalid_count));
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM model_runs WHERE json_extract(response_json, '$.redacted') = 1") ==
        static_cast<std::int64_t>(invalid_count));
  CHECK(database.scalar_integer("SELECT COUNT(*) FROM proposals") == 0);
  CHECK(std::filesystem::is_empty(root / "vault"));
}

TEST_CASE("page transcription sends the image and draft and expects plain text", "[page-suggestion]") {
  auto http = std::make_shared<RecordingHttpClient>();
  kc::models::OllamaLanguageModel model({.model = "fixture-vision"}, http);

  // LaTeX backslashes must survive, and a fence around the reply must not.
  http->next_response = ollama_envelope("```text\n$\\frac{1}{2} \\neq x$\n```");
  CHECK(kc::models::transcribe_page(model, "Ma", " rough draft \n") == "$\\frac{1}{2} \\neq x$\n");
  const auto body = nlohmann::json::parse(http->last_request.json_body);
  CHECK(body.at("model") == "fixture-vision");
  CHECK_FALSE(body.contains("format"));
  CHECK(body.at("think") == false);
  CHECK(body.at("messages")[1].at("images") == nlohmann::json{"TWE="});
  CHECK(body.at("messages")[1].at("content").get<std::string>().ends_with("\nrough draft"));

  // Standard base64 vectors cover every padding length and high bytes.
  const auto encoded = [&](const std::string& image) {
    static_cast<void>(kc::models::transcribe_page(model, image, ""));
    return nlohmann::json::parse(http->last_request.json_body)
        .at("messages")[1].at("images")[0].get<std::string>();
  };
  CHECK(encoded("M") == "TQ==");
  CHECK(encoded("Man") == "TWFu");
  CHECK(encoded("\xff\xfe\xfd\xfc") == "//79/A==");

  // A blank page gives an empty suggestion rather than a lone newline.
  http->next_response = ollama_envelope(" \n");
  CHECK(kc::models::transcribe_page(model, "Ma", "").empty());

  // A reply cut off at the token limit must not pass as a complete page.
  auto cut_off = nlohmann::json::parse(ollama_envelope("half a page").body);
  cut_off["done_reason"] = "length";
  http->next_response = {.status_code = 200, .body = cut_off.dump()};
  CHECK_THROWS_AS(kc::models::transcribe_page(model, "Ma", ""), kc::models::ModelAdapterError);
}

TEST_CASE("structured generation keeps its request shape", "[page-suggestion]") {
  auto http = std::make_shared<RecordingHttpClient>();
  http->next_response = ollama_envelope("{}");
  kc::models::OllamaLanguageModel model({}, http);
  static_cast<void>(model.generate({.system_prompt = "s", .user_prompt = "u",
                                    .response_schema = {{"type", "object"}}}));
  const auto body = nlohmann::json::parse(http->last_request.json_body);
  CHECK(body.at("format") == nlohmann::json{{"type", "object"}});
  CHECK(body.at("options") == nlohmann::json{{"temperature", 0}});
  CHECK_FALSE(body.contains("think"));
  CHECK_FALSE(body.at("messages")[1].contains("images"));
}
