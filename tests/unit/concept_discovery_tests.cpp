// Pure parts of bulk concept discovery: strict reply parsing, identity merge,
// page windows, the concept-list file, and the batch approval token.

#include "kc/compiler/compiler.hpp"
#include "kc/models/concept_discovery.hpp"
#include "kc/vault/preview.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace {

const kc::models::ConceptDiscoveryRequest request{
    .pages = {{2, "Two"}, {3, "Three"}}, .known_titles = {"Bayes' Law"}};

}  // namespace

TEST_CASE("discovery prompt constrains pages and offers known titles", "[bulk]") {
  const auto prompt = kc::models::build_concept_discovery_prompt(request);
  const auto& pages = prompt.response_schema["properties"]["concepts"]["items"]["properties"]["pages"];
  CHECK(pages["items"]["enum"] == nlohmann::json::array({2, 3}));
  CHECK(prompt.user_prompt.find("[\"Bayes' Law\"]") != std::string::npos);
  CHECK(prompt.user_prompt.find("\"page\":3") != std::string::npos);
}

TEST_CASE("discovery replies are parsed strictly", "[bulk]") {
  const auto parsed = kc::models::parse_concept_discovery_response(
      R"({"concepts":[{"title":"Bayes' Law","pages":[3,2,3]}]})", request);
  REQUIRE(parsed);
  REQUIRE(parsed.value->size() == 1U);
  CHECK(parsed.value->front().pages == std::vector<std::uint32_t>{2, 3});

  for (const auto* reply : {
           "not json",
           R"({"concepts":[],"extra":1})",
           R"({"concepts":[{"title":"A","pages":[2],"why":"x"}]})",
           R"({"concepts":[{"title":"","pages":[2]}]})",
           R"({"concepts":[{"title":"A","pages":[]}]})",
           R"({"concepts":[{"title":"A","pages":[4]}]})",
           R"({"concepts":[{"title":"A","pages":[2.0]}]})",
           R"({"concepts":[{"title":"A","pages":[true]}]})",
           R"({"concepts":[{"title":7,"pages":[2]}]})",
       }) {
    CAPTURE(reply);
    CHECK_FALSE(kc::models::parse_concept_discovery_response(reply, request));
  }
}

TEST_CASE("identity merge unions pages and never renames", "[bulk]") {
  const auto merged = kc::compiler::merge_concept_candidates({
      {"Café", {4}},
      {" CAFE\u0301 ", {1, 4}},
      {"Straße", {2}},
      {"STRASSE", {3}},
      {"Bayes' Law", {2}},
      {"Bayes' Theorem", {2}},  // different words: no semantic merge
      {"Topic?", {1}},
      {"C++", {5}},
      {"A-B", {1}},
      {"A B", {1}},
  });
  REQUIRE(merged.concepts.size() == 6U);
  CHECK(merged.concepts[0].title == "Café");
  CHECK(merged.concepts[0].pages == std::vector<std::uint32_t>{1, 4});
  CHECK(merged.concepts[1].title == "Straße");
  CHECK(merged.concepts[1].pages == std::vector<std::uint32_t>{2, 3});
  CHECK(merged.concepts[2].title == "Bayes' Law");
  CHECK(merged.concepts[3].title == "Bayes' Theorem");
  CHECK(merged.concepts[4].title == "C++");
  CHECK(merged.concepts[5].title == "A-B");
  REQUIRE(merged.skipped.size() == 2U);
  CHECK(merged.skipped[0].title == "Topic?");
  CHECK(merged.skipped[1].title == "A B");
}

TEST_CASE("discovery windows keep whole pages within the budget", "[bulk]") {
  const auto windows = kc::compiler::discovery_windows(
      {{1, std::string(4, 'a')}, {2, std::string(4, 'b')}, {3, std::string(20, 'c')}, {4, "d"}}, 10U);
  REQUIRE(windows.size() == 3U);
  CHECK(windows[0].size() == 2U);
  CHECK(windows[1].front().page_number == 3U);  // longer than the budget, alone
  CHECK(windows[2].front().page_number == 4U);
  CHECK(kc::compiler::discovery_windows({}).empty());
}

TEST_CASE("concept lists round-trip and reject malformed edits", "[bulk]") {
  kc::compiler::ConceptDiscoveryResult result{
      .source_id = {"src_1"}, .source_version_id = {"ver_1"}, .model = "m"};
  result.concepts.push_back({.title = "Bayes' Law", .pages = {2, 3}});
  result.skipped.push_back({"Topic?", "not portable", {1}});
  const auto document = kc::compiler::concept_list_json(result);
  CHECK(document["concepts"][0]["action"] == "create");

  const auto list = kc::compiler::parse_concept_list(document);
  CHECK(list.source_id.value == "src_1");
  CHECK(list.source_version_id.value == "ver_1");
  REQUIRE(list.concepts.size() == 1U);
  CHECK(list.concepts.front().pages == std::vector<std::uint32_t>{2, 3});

  // A user deleting entries is the intended edit.
  auto trimmed = document;
  trimmed["concepts"] = nlohmann::json::array();
  CHECK(kc::compiler::parse_concept_list(trimmed).concepts.empty());

  const auto rejects = [&](auto change) {
    auto edited = document;
    change(edited);
    CHECK_THROWS_AS(kc::compiler::parse_concept_list(edited), kc::compiler::CompilerError);
  };
  rejects([](nlohmann::json& value) { value["kind"] = "other"; });
  rejects([](nlohmann::json& value) { value["version"] = 2; });
  rejects([](nlohmann::json& value) { value.erase("source_version_id"); });
  rejects([](nlohmann::json& value) { value["concepts"][0]["pages"] = nlohmann::json::array(); });
  rejects([](nlohmann::json& value) { value["concepts"][0]["pages"] = {0}; });
  rejects([](nlohmann::json& value) { value["concepts"][0].erase("title"); });
  rejects([](nlohmann::json& value) {
    value["concepts"].push_back({{"title", "BAYES' LAW"}, {"pages", {4}}});
  });
}

TEST_CASE("batch tokens bind the exact set and each preview", "[bulk]") {
  const auto preview = [](std::string id, std::string token) {
    kc::vault::ArticlePreview value{.proposal_id = {std::move(id)}};
    value.token = std::move(token);
    return value;
  };
  const auto ab = kc::vault::batch_token({preview("prp_a", "1"), preview("prp_b", "2")});
  CHECK(ab.size() == 64U);
  // Order of inspection does not matter; content and membership do.
  CHECK(kc::vault::batch_token({preview("prp_b", "2"), preview("prp_a", "1")}) == ab);
  CHECK(kc::vault::batch_token({preview("prp_a", "1")}) != ab);
  CHECK(kc::vault::batch_token({preview("prp_a", "1"), preview("prp_b", "3")}) != ab);
  CHECK(kc::vault::batch_token({preview("prp_a", "1"), preview("prp_b", "2"), preview("prp_c", "4")}) != ab);
}
