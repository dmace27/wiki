#include "kc/service/kc_service.h"
#include "kc/service/service.hpp"

#include "../page_image_fixture.hpp"
#include "../test_support.hpp"

#include "kc/domain/sha256.hpp"
#include "kc/import/source_importer.hpp"
#include "kc/review/review_service.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <set>
#include <string>
#include <vector>

using nlohmann::json;
namespace fs = std::filesystem;

namespace {

void write(const fs::path& path, const std::string& content) {
  std::ofstream(path, std::ios::binary) << content;
}

std::string read(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input), {}};
}

/// Ollama, as far as the service can tell. `running` turns it off.
class FakeOllama final : public kc::models::HttpClient {
 public:
  bool running{true};
  std::set<std::string> missing;
  std::vector<std::string> loaded;
  std::vector<std::string> requests;  ///< "GET /api/tags", with POST bodies after a space.
  std::function<std::string(const json&)> answer = [](const json&) { return "Read again: 51 apples"; };

  kc::models::HttpResponse get(const kc::models::HttpRequest& request) override {
    note("GET ", request.url, "");
    json models = json::array();
    if (request.url.ends_with("/api/ps")) {
      for (const auto& name : loaded) models.push_back({{"name", name}});
    } else {
      models = {{{"name", "zeta:1b"}, {"details", {{"family", "llama"}}}},
                {{"name", "embed:latest"}, {"details", {{"family", "nomic-bert"}}}},
                {{"name", "alpha:2b"}, {"details", {{"family", "gemma3"}}}}};
    }
    return {200, json{{"models", models}}.dump()};
  }

  kc::models::HttpResponse post_json(const kc::models::HttpRequest& request) override {
    note("POST ", request.url, request.json_body);
    const auto body = json::parse(request.json_body);
    if (request.url.ends_with("/api/show")) {
      return {missing.contains(body.at("model").get<std::string>()) ? 404 : 200, "{}"};
    }
    if (request.url.ends_with("/api/generate")) return {200, "{}"};
    return {200, json{{"done", true}, {"message", {{"content", answer(body)}}}}.dump()};
  }

  [[nodiscard]] std::size_t count(const std::string_view part) const {
    return static_cast<std::size_t>(std::ranges::count_if(
        requests, [&](const auto& line) { return line.find(part) != std::string::npos; }));
  }

 private:
  void note(const std::string& verb, const std::string& url, const std::string& body) {
    requests.push_back(verb + url.substr(url.find("/api")) + " " + body);
    if (!running) throw kc::models::HttpError("could not connect");
  }
};

/// Page 1 has embedded text; pages 2 to 4 need recognition.
class FakePdf final : public kc::extraction::PdfAdapter {
 public:
  [[nodiscard]] std::string_view name() const noexcept override { return "fake-pdf"; }
  [[nodiscard]] std::vector<kc::extraction::RenderedPage> render_pages(const fs::path&,
                                                                       const fs::path& output) override {
    std::vector<kc::extraction::RenderedPage> pages;
    for (std::uint32_t number = 1; number <= 4U; ++number) {
      const auto path = output / ("p-" + std::to_string(number) + ".png");
      kc::test::PageImage().fill(20U, 20U * number, 200U, 9U).save(path);
      pages.push_back({number, path});
    }
    return pages;
  }
  [[nodiscard]] std::optional<std::string> extract_native_text(const fs::path&, const std::uint32_t page,
                                                               const fs::path&) override {
    if (page != 1U) return std::nullopt;
    return "This typed page explains conditional probability in full sentences.";
  }
};

/// Page 4 fails until `page_four_works`.
class FakeOcr final : public kc::extraction::OcrProvider {
 public:
  explicit FakeOcr(const bool* page_four_works) : page_four_works_(page_four_works) {}
  [[nodiscard]] std::string_view name() const noexcept override { return "fake-ocr"; }
  [[nodiscard]] kc::extraction::OcrResult recognize(const fs::path& image) override {
    if (image.filename() == "p-4.png" && !*page_four_works_) return {.error_message = "unreadable"};
    return {.succeeded = true, .text = "First reading of " + image.stem().string()};
  }

 private:
  const bool* page_four_works_;
};

/// Compile answers: one cited sentence, naming the concept.
std::string compile_answer(const json& request) {
  const auto system = request.at("messages").at(0).at("content").get<std::string>();
  const auto user = request.at("messages").at(1).at("content").get<std::string>();
  if (system.find("concept discovery stage") != std::string::npos) {
    return json{{"concepts", {{{"title", "Markov Chains"}, {"pages", {1}}},
                              {{"title", "Stationary Distribution"}, {"pages", {1}}}}}}
        .dump();
  }
  const auto begin = user.find("Target:\n") + 8U;
  const auto target = json::parse(user.substr(begin, user.find("\n\nEvidence excerpts:", begin) - begin));
  const auto title = target.at("concept").get<std::string>();
  return json{{"schema_version", 1},
              {"operation", target.at("operation")},
              {"article", {{"title", title}, {"slug", target.at("slug")}, {"aliases", json::array()}}},
              {"sections",
               {{{"key", "working_explanation"},
                 {"heading", "Explanation"},
                 {"blocks", {{{"kind", "paragraph"}, {"text", "The notes explain " + title + "."}, {"citations", {1}}}}}}}},
              {"related_concepts", json::array()}}
      .dump();
}

struct App {
  kc::test::TemporaryDirectory scratch;
  fs::path project = fs::weakly_canonical(scratch.path()) / "project";
  std::shared_ptr<FakeOllama> ollama = std::make_shared<FakeOllama>();
  bool page_four_works{false};
  std::vector<json> events;
  kc::service::Service service{{.http = ollama,
                                .commands = {},
                                .pdf = [] { return std::make_unique<FakePdf>(); },
                                .ocr = [this] { return std::make_unique<FakeOcr>(&page_four_works); },
                                .migrations = fs::path(KC_TEST_MIGRATIONS_DIR)}};

  App() = default;
  /// Most tests start from an empty project.
  static std::unique_ptr<App> open() {
    auto app = std::make_unique<App>();
    static_cast<void>(app->ok("project.open", {{"create", true}}));
    return app;
  }

  json response(const std::string& method, const json& params) {
    return json::parse(service.call(
        json{{"method", method}, {"project", project.string()}, {"params", params}}.dump()));
  }
  json ok(const std::string& method, const json& params = json::object()) {
    const auto answer = response(method, params);
    INFO(method << ": " << answer.dump());
    REQUIRE(answer.at("ok") == true);
    return answer.at("result");
  }
  /// The error, whose message must be written for a person.
  json fails(const std::string& method, const json& params, const std::string& code) {
    const auto answer = response(method, params);
    INFO(method << ": " << answer.dump());
    REQUIRE(answer.at("ok") == false);
    CHECK(answer.at("error").at("code") == code);
    const auto message = answer.at("error").at("message").get<std::string>();
    CHECK(message.ends_with('.'));
    CHECK(message.find("kc ") == std::string::npos);
    CHECK(message.find("--") == std::string::npos);
    CHECK(message.find("proposal") == std::string::npos);
    return answer.at("error");
  }
  /// Run a job to its last event, keeping all of them in `events`.
  json job(const std::string& method, const json& params) {
    events.clear();
    const auto finished = service.run(
        method, json{{"method", method}, {"project", project.string()}, {"params", params}}.dump(),
        [&](const json& event) { events.push_back(event); });
    REQUIRE_FALSE(events.empty());
    CHECK(finished == (events.back().at("event") == "done"));
    return events.back();
  }
  json done(const std::string& method, const json& params) {
    const auto last = job(method, params);
    INFO(method << ": " << last.dump());
    REQUIRE(last.at("event") == "done");
    return last.at("result");
  }
  json items() const {
    auto found = json::array();
    for (const auto& event : events) {
      if (event.at("event") == "item") found.push_back(event);
    }
    return found;
  }

  std::string import(const std::string& name, const std::string& content, const bool handwritten = false) {
    const auto path = scratch.path() / name;
    write(path, content);
    const auto file = ok("notes.import", {{"paths", {path.string()}}, {"handwritten", handwritten}})["files"][0];
    INFO(file.dump());
    REQUIRE_FALSE(file.contains("error"));
    return file.at("note_id");
  }
  std::string read_scan() {
    const auto note = import("Week 1.pdf", "%PDF-1.4\nfixture");
    static_cast<void>(done("notes.read", {{"note_id", note}, {"retry_failed", false}}));
    return note;
  }
  json page(const std::string& note, const std::size_t number) {
    return ok("notes.pages", {{"note_id", note}})["pages"][number - 1U];
  }
  static json save_params(const std::string& note, const json& page, const std::string& text) {
    return {{"note_id", note}, {"page_number", page["page_number"]}, {"page_id", page["page_id"]},
            {"expected_text_sha256", page["text_sha256"]}, {"text", text}};
  }
  /// Typed notes, two concepts found, and one article waiting for each.
  std::string write_articles() {
    ollama->answer = compile_answer;
    const auto note = import("Chains.txt", "A Markov chain has a stationary distribution.\n");
    static_cast<void>(done("notes.read", {{"note_id", note}}));
    static_cast<void>(done("notes.find_concepts", {{"note_id", note}}));
    static_cast<void>(done("notes.write", {{"note_id", note},
                                           {"version_id", version(note)},
                                           {"titles", {"Markov Chains", "Stationary Distribution"}}}));
    return note;
  }
  std::string version(const std::string& note) {
    return ok("notes.pages", {{"note_id", note}}).at("version_id");
  }
  json new_articles() { return ok("articles.new")["articles"]; }
  json add(const json& article, const std::string& token) {
    return ok("articles.add", {{"items", {{{"proposal_id", article["proposal_id"]}, {"token", token}}}}})["results"][0];
  }
  std::vector<fs::path> review_folders(const std::string& note) {
    std::vector<fs::path> folders;
    std::error_code error;
    for (const auto& entry :
         fs::directory_iterator(project / ".knowledge-compiler" / "app-review" / note, error)) {
      folders.push_back(entry.path());
    }
    return folders;
  }
};

}  // namespace

TEST_CASE("the C functions answer anything without throwing", "[service]") {
  for (const char* request : {"", "nonsense", "[]", "{}", R"({"method":"project.status"})", "\xff\xfe",
                              R"({"method":7,"project":"/x"})", R"({"method":"project.status","project":"relative"})",
                              R"({"method":"project.status","project":"/x","params":[]})",
                              R"({"method":"no.such","project":"/x"})"}) {
    INFO(request);
    char* response = kc_service_call(request);
    REQUIRE(response != nullptr);
    const auto answer = json::parse(response);
    kc_service_free(response);
    CHECK(answer.at("ok") == false);
    CHECK(answer.at("error").at("code") == "invalid_input");
  }
  char* response = kc_service_call(nullptr);
  REQUIRE(response != nullptr);
  CHECK(json::parse(response).at("ok") == false);
  kc_service_free(response);
  kc_service_free(nullptr);
}

TEST_CASE("projects are created, opened, and refused with clear codes", "[service]") {
  App app;
  app.fails("project.status", nullptr, "missing_project");
  app.fails("project.open", {{"create", false}}, "missing_project");
  CHECK_FALSE(fs::exists(app.project));

  const auto status = app.ok("project.open", {{"create", true}})["status"];
  CHECK(status["project_root"] == app.project.string());
  CHECK(fs::path(status["vault_path"].get<std::string>()).is_absolute());
  CHECK(status["needs_recovery"] == false);
  CHECK(app.ok("project.open", {{"create", false}})["status"] == status);
  CHECK(app.ok("project.status") == status);

  // Migrations the project doesn't have yet mean it needs setup.
  const auto newer = app.scratch.path() / "migrations";
  fs::copy(KC_TEST_MIGRATIONS_DIR, newer);
  write(newer / "999_future.sql", "CREATE TABLE future_table(id INTEGER);\n");
  const kc::service::Service updated({.http = app.ollama, .commands = {}, .pdf = {}, .ocr = {}, .migrations = newer});
  const auto ask = [&](const bool create) {
    return json::parse(updated.call(json{{"method", "project.open"}, {"project", app.project.string()},
                                         {"params", {{"create", create}}}}.dump()));
  };
  CHECK(ask(false).at("error").at("code") == "needs_setup");
  CHECK(ask(true).at("ok") == true);
  CHECK(ask(false).at("ok") == true);

  write(app.project / "kc.json", "{ broken");
  app.fails("project.open", {{"create", false}}, "invalid_project");
  app.fails("project.open", {{"create", true}}, "invalid_project");
  CHECK(read(app.project / "kc.json") == "{ broken");
}

TEST_CASE("settings change only the two models", "[service]") {
  const auto app = App::open();
  const auto path = app->project / "kc.json";
  auto config = nlohmann::ordered_json::parse(read(path));
  config["providers"]["llm"]["ollama"]["timeout_seconds"] = 77;
  config["providers"]["ocr"]["language"] = "eng+deu";
  write(path, config.dump(2));

  auto settings = app->ok("project.settings");
  CHECK(settings["ollama_running"] == true);
  CHECK(settings["installed_models"] == json{"alpha:2b", "zeta:1b"});

  settings = app->ok("project.save_settings", {{"write_model", "alpha:2b"}, {"page_model", "zeta:1b"}});
  CHECK(settings["write_model"] == "alpha:2b");
  CHECK(settings["page_model"] == "zeta:1b");
  config["providers"]["llm"]["ollama"]["model"] = "alpha:2b";
  config["providers"]["llm"]["ollama"]["vision_model"] = "zeta:1b";
  CHECK(nlohmann::ordered_json::parse(read(path)).dump() == config.dump());
  app->fails("project.save_settings", {{"write_model", ""}, {"page_model", "x"}}, "invalid_input");
  app->fails("project.save_settings", {{"write_model", "x"}}, "invalid_input");

  app->ollama->running = false;
  settings = app->ok("project.settings");
  CHECK(settings["ollama_running"] == false);
  CHECK(settings["installed_models"] == json::array());

  const auto checks = app->ok("project.health")["checks"];
  const auto model = std::find_if(checks.begin(), checks.end(),
                                  [](const json& check) { return check["name"] == "Writing model"; });
  REQUIRE(model != checks.end());
  CHECK((*model)["outcome"] == "failed");
  CHECK((*model)["detail"] == "Ollama isn't running");
}

TEST_CASE("releasing models unloads only what is configured and loaded", "[service]") {
  const auto app = App::open();
  static_cast<void>(app->ok("project.save_settings", {{"write_model", "alpha"}, {"page_model", "zeta:1b"}}));
  app->ollama->loaded = {"alpha:latest", "other:7b"};
  CHECK(app->ok("project.release_models") == json::object());
  CHECK(app->ollama->count("/api/generate") == 1U);
  CHECK(app->ollama->count(R"("model":"alpha:latest")") == 1U);
  app->ollama->running = false;
  CHECK(app->ok("project.release_models") == json::object());
}

TEST_CASE("adding notes reports each file on its own", "[service]") {
  const auto app = App::open();
  const auto text = app->scratch.path() / "Limits.md";
  write(text, "# Limits\n");
  write(app->scratch.path() / "photo.heic", "x");
  const auto files = app->ok("notes.import", {{"paths", {text.string(), (app->scratch.path() / "photo.heic").string(),
                                                         (app->scratch.path() / "gone.pdf").string(),
                                                         app->scratch.path().string()}},
                                              {"handwritten", true}})["files"];
  REQUIRE(files.size() == 4U);
  CHECK(files[0]["already_imported"] == false);
  for (const auto index : {1U, 2U, 3U}) {
    CHECK(files[index]["error"].is_string());
    CHECK_FALSE(files[index].contains("note_id"));
  }
  const auto again = app->ok("notes.import", {{"paths", {text.string()}}, {"handwritten", false}})["files"][0];
  CHECK(again["already_imported"] == true);
  CHECK(again["note_id"] == files[0]["note_id"]);

  const auto notes = app->ok("project.status")["notes"];
  REQUIRE(notes.size() == 1U);
  CHECK(notes[0]["name"] == "Limits");
  CHECK(notes[0]["handwritten"] == false);  // Text is never handwriting.
  CHECK(notes[0]["was_read"] == false);
}

TEST_CASE("an interrupted handwriting conversion still needs reading after reopening", "[service]") {
  const auto app = App::open();
  const auto note = app->import("Again.pdf", "%PDF-1.4\nfixture");
  static_cast<void>(app->done("notes.read", {{"note_id", note}, {"retry_failed", false}}));
  CHECK(app->import("Again.pdf", "%PDF-1.4\nfixture", true) == note);
  CHECK(app->ok("project.open", {{"create", false}})["status"]["notes"][0]["was_read"] == false);
  static_cast<void>(app->done("notes.read", {{"note_id", note}, {"retry_failed", false}}));
  CHECK(app->ok("project.status")["notes"][0]["was_read"] == true);
}

TEST_CASE("marking a reviewed scan as handwriting outside the app keeps it readable", "[service]") {
  const auto app = App::open();
  const auto note = app->read_scan();
  static_cast<void>(app->ok("notes.save_page", App::save_params(note, app->page(note, 2), "Checked")));
  kc::source_import::SourceImporter importer(app->project);
  static_cast<void>(importer.import_file(app->scratch.path() / "Week 1.pdf",
                                         {.source_id = kc::domain::SourceId{note}, .handwritten = true}));
  const auto status = app->ok("project.status")["notes"][0];
  CHECK(status["handwritten"] == true);
  CHECK(status["was_read"] == true);
  CHECK(app->page(note, 2)["text"] == "Checked");
}

TEST_CASE("reading reports progress and retries only failed pages", "[service]") {
  const auto app = App::open();
  const auto note = app->import("Week 1.pdf", "%PDF-1.4\nfixture");
  CHECK(app->done("notes.read", {{"note_id", note}, {"retry_failed", false}}) == json{{"pages", 4}, {"failed", 1}});
  std::vector<std::string> labels;
  for (const auto& event : app->events) {
    if (event["event"] == "progress") labels.push_back(event.value("label", ""));
  }
  CHECK(labels == std::vector<std::string>{"Opening the PDF", "Page 1", "Page 2", "Page 3", "Page 4", ""});
  CHECK(app->events[0]["total"].is_null());
  CHECK(app->events[1]["done"] == 0);
  CHECK(app->events[1]["total"] == 4);
  CHECK(app->events[5]["done"] == 4);

  const auto listed = app->ok("project.status")["notes"][0];
  CHECK(listed["pages"] == json{{"total", 4}, {"ready", 1}, {"to_check", 2}, {"failed", 1}, {"blank", 0}});
  CHECK(listed["without_suggestion"] == 3);

  const auto kept = app->page(note, 2)["page_id"];
  app->page_four_works = true;
  CHECK(app->done("notes.read", {{"note_id", note}, {"retry_failed", true}})["failed"] == 0);
  CHECK(app->page(note, 4)["state"] == "to_check");
  CHECK(app->page(note, 2)["page_id"] == kept);

  CHECK(app->job("notes.read", {{"note_id", "src_nope"}})["error"]["code"] == "not_found");
  CHECK(app->job("notes.unknown", json::object())["error"]["code"] == "invalid_input");
}

TEST_CASE("saving a page needs the exact page that was shown", "[service]") {
  const auto app = App::open();
  const auto note = app->read_scan();
  const auto shown = app->page(note, 2);
  CHECK(shown["state"] == "to_check");
  CHECK(fs::is_regular_file(shown["image_path"].get<std::string>()));

  const auto saved = app->ok("notes.save_page", App::save_params(note, shown, "Checked text"))["page"];
  CHECK(saved["state"] == "checked");
  CHECK(saved["text"] == "Checked text");
  CHECK(saved["text_sha256"] == kc::domain::sha256_text("Checked text"));
  CHECK(app->page(note, 2) == saved);
  app->fails("notes.save_page", App::save_params(note, shown, "Late text"), "changed");
  auto stale_text = App::save_params(note, saved, "Late text");
  stale_text["expected_text_sha256"] = shown["text_sha256"];
  app->fails("notes.save_page", stale_text, "changed");

  // A checked page can be fixed again, and a failed one can be typed in.
  CHECK(app->ok("notes.save_page", App::save_params(note, saved, "Better text"))["page"]["text"] == "Better text");
  const auto failed = app->page(note, 4);
  CHECK(failed["state"] == "failed");
  CHECK(app->ok("notes.save_page", App::save_params(note, failed, "Typed by hand"))["page"]["state"] == "checked");

  // Saving no text says the page is empty. It can still be typed in later,
  // and an outdated view can't empty a page.
  const auto third = app->page(note, 3);
  const auto emptied = app->ok("notes.save_page", App::save_params(note, third, " \n"))["page"];
  CHECK(emptied["state"] == "blank");
  CHECK(emptied["text"] == "");
  app->fails("notes.save_page", App::save_params(note, third, ""), "changed");
  CHECK(app->ok("notes.save_page", App::save_params(note, emptied, "Words after all"))["page"]["state"] == "checked");

  auto absent = App::save_params(note, saved, "x");
  absent["page_number"] = 9;
  app->fails("notes.save_page", absent, "not_found");
  app->fails("notes.pages", {{"note_id", "src_nope"}}, "not_found");

}

TEST_CASE("a cited page can be shown as it was when it was cited", "[service]") {
  const auto app = App::open();
  const auto note = app->write_articles();
  const auto source = app->new_articles()[0]["sources"][0];
  const auto cited = app->page(note, 1);
  CHECK(source["page_id"] == cited["page_id"]);
  static_cast<void>(app->ok("notes.save_page", App::save_params(note, cited, "Rewritten later")));
  CHECK(app->page(note, 1)["page_id"] != cited["page_id"]);
  const auto old = app->ok("page.show", {{"page_id", source["page_id"]}});
  CHECK(old["text"] == cited["text"]);
  CHECK(old["note_name"] == "Chains");
  CHECK(old["note_id"] == note);
  CHECK(old["page_number"] == 1);
  // The article keeps citing that old page, so it can still be added.
  CHECK(app->new_articles()[0]["valid"] == true);
  app->fails("page.show", {{"page_id", "pg_nope"}}, "not_found");
}

TEST_CASE("suggestions live in a folder the app cleans up", "[service]") {
  const auto app = App::open();
  const auto note = app->read_scan();
  CHECK(app->done("notes.suggest", {{"note_id", note}}) == json{{"suggested", 3}, {"failed", 0}});
  CHECK(app->items().size() == 3U);
  CHECK(app->review_folders(note).size() == 1U);
  CHECK(app->ok("project.status")["notes"][0]["without_suggestion"] == 0);

  const auto suggestion = app->page(note, 2)["suggestion"];
  CHECK(suggestion["text"].get<std::string>().starts_with("Read again: 51 apples"));
  REQUIRE_FALSE(suggestion["flags"].empty());
  CHECK(suggestion["flags"][0]["line"] == 1);
  CHECK(suggestion["flags"][0]["reasons"].dump().find("51") != std::string::npos);

  // They stay when the project folder is copied or moved.
  const auto home = app->project;
  app->project = home.parent_path() / "copy";
  fs::copy(home, app->project, fs::copy_options::recursive);
  CHECK(app->page(note, 2)["suggestion"] == suggestion);
  fs::rename(home, home.parent_path() / "gone");
  CHECK(app->page(note, 2)["suggestion"] == suggestion);

  const auto asked = app->ollama->count("/api/chat");
  CHECK(app->done("notes.suggest", {{"note_id", note}}) == json{{"suggested", 0}, {"failed", 0}});
  CHECK(app->ollama->count("/api/chat") == asked);

  for (const auto number : {2U, 3U, 4U}) {
    static_cast<void>(app->ok("notes.save_page", App::save_params(note, app->page(note, number), "Checked")));
  }
  CHECK(app->review_folders(note).empty());
}

TEST_CASE("editing a queued draft during transcription advances progress", "[service]") {
  const auto app = App::open();
  const auto note = app->read_scan();
  const auto folder = app->scratch.path() / "my review";
  const auto batch = kc::review::ReviewService(app->project).export_pending_pages({note}, folder);
  REQUIRE(batch.pages.size() == 3U);
  app->ollama->answer = [draft = batch.pages[1].text_path](const json&) {
    write(draft, "Edited during transcription");
    return "Transcribed";
  };
  CHECK(app->done("notes.suggest", {{"note_id", note}}) == json{{"suggested", 2}, {"failed", 0}});
  std::vector<int> progress;
  for (const auto& event : app->events) {
    if (event["event"] == "progress") progress.push_back(event.at("done").get<int>());
  }
  CHECK(progress == std::vector<int>{0, 1, 2, 3});
  CHECK(app->items().size() == 2U);
}

TEST_CASE("suggestions reuse a folder the user exported and never remove it", "[service]") {
  const auto app = App::open();
  const auto note = app->read_scan();
  const auto folder = app->scratch.path() / "my review";
  static_cast<void>(kc::review::ReviewService(app->project).export_pending_pages({note}, folder));
  static_cast<void>(app->done("notes.suggest", {{"note_id", note}}));
  CHECK(app->review_folders(note).empty());
  CHECK(app->page(note, 2).contains("suggestion"));

  // Retrying the failed page gives it a new ID, so the folder no longer
  // covers it. The other suggestions move to the app's own folder.
  app->page_four_works = true;
  static_cast<void>(app->done("notes.read", {{"note_id", note}, {"retry_failed", true}}));
  CHECK(app->done("notes.suggest", {{"note_id", note}})["suggested"] == 1);
  CHECK(app->review_folders(note).size() == 1U);
  for (const auto number : {2U, 3U, 4U}) {
    const auto page = app->page(note, number);
    CHECK(page.contains("suggestion"));
    static_cast<void>(app->ok("notes.save_page", App::save_params(note, page, "Checked")));
  }
  CHECK(app->review_folders(note).empty());
  CHECK(fs::is_regular_file(folder / "manifest.json"));
}

TEST_CASE("jobs explain a missing model before any work", "[service]") {
  const auto app = App::open();
  const auto note = app->read_scan();
  app->ollama->running = false;
  auto last = app->job("notes.suggest", {{"note_id", note}});
  CHECK(last["error"]["code"] == "model_unavailable");
  CHECK(last["error"]["message"] == "Ollama isn't running. Open it, then try again.");
  CHECK(app->review_folders(note).empty());

  app->ollama->running = true;
  static_cast<void>(app->ok("project.save_settings", {{"write_model", "alpha:2b"}, {"page_model", "zeta:1b"}}));
  app->ollama->missing = {"zeta:1b", "alpha:2b"};
  CHECK(app->job("notes.suggest", {{"note_id", note}})["error"]["code"] == "model_unavailable");
  CHECK(app->job("notes.find_concepts", {{"note_id", note}})["error"]["code"] == "model_unavailable");
}

TEST_CASE("concepts remember pages skipped before review", "[service]") {
  const auto app = App::open();
  const auto note = app->read_scan();
  app->ollama->answer = compile_answer;
  static_cast<void>(app->done("notes.find_concepts", {{"note_id", note}}));
  for (const auto number : {2U, 3U, 4U}) {
    static_cast<void>(app->ok("notes.save_page", App::save_params(note, app->page(note, number), "Checked")));
  }
  CHECK(app->ok("notes.concepts", {{"note_id", note}})["incomplete"] == true);
  static_cast<void>(app->done("notes.find_concepts", {{"note_id", note}}));
  CHECK(app->ok("notes.concepts", {{"note_id", note}})["incomplete"] == false);
}

TEST_CASE("a saved search with failed windows still offers its concepts", "[service]") {
  const auto app = App::open();
  const auto note = app->write_articles();
  const auto path = app->project / ".knowledge-compiler" / "app-concepts" / (note + ".json");
  auto saved = json::parse(read(path));
  saved["complete"] = false;
  write(path, saved.dump());
  const auto list = app->ok("notes.concepts", {{"note_id", note}});
  CHECK(list["incomplete"] == true);
  CHECK(list["concepts"].size() == 2U);
}

TEST_CASE("concepts are saved, refreshed, and marked stale", "[service]") {
  const auto app = App::open();
  const auto unread = app->import("Later.txt", "Some later notes.\n");
  CHECK(app->ok("notes.concepts", {{"note_id", unread}}) ==
        json{{"found", false}, {"stale", false}, {"incomplete", false}, {"concepts", json::array()}});
  CHECK(app->job("notes.find_concepts", {{"note_id", unread}})["error"]["code"] == "invalid_input");

  const auto note = app->write_articles();
  auto list = app->ok("notes.concepts", {{"note_id", note}});
  CHECK(list["found"] == true);
  CHECK(list["stale"] == false);
  CHECK(list["incomplete"] == false);
  CHECK(list["version_id"] == app->version(note));
  CHECK(list["concepts"][0]["pages"] == json{1});
  // Found as new, but an article is waiting for each by now.
  CHECK(list["concepts"][0]["action"] == "waiting");

  const auto articles = app->new_articles();
  CHECK(app->add(articles[0], articles[0]["token"])["added"] == true);
  CHECK(app->ok("articles.discard", {{"proposal_id", articles[1]["proposal_id"]}}) == json::object());
  list = app->ok("notes.concepts", {{"note_id", note}});
  CHECK(list["concepts"][0]["action"] == "update");
  CHECK(list["concepts"][0]["article_id"].is_string());
  CHECK(list["concepts"][1]["action"] == "create");
}

TEST_CASE("writing keeps to the version whose concepts were shown", "[service]") {
  const auto app = App::open();
  const auto note = app->write_articles();
  CHECK(app->new_articles().size() == 2U);
  // A typed title is written from matching text, repeated ones only once.
  CHECK(app->done("notes.write", {{"note_id", note}, {"version_id", app->version(note)},
                                  {"titles", {"Markov Chain", "markov  chain", "Markov Chains"}}}) ==
        json{{"written", 1}, {"failed", 0}});
  const auto items = app->items();
  REQUIRE(items.size() == 2U);
  CHECK(items[0]["outcome"] == "proposed");
  CHECK(items[0]["proposal_id"].is_string());
  CHECK(items[1]["outcome"] == "already_open");

  CHECK(app->done("notes.write", {{"note_id", note}, {"version_id", app->version(note)},
                                  {"titles", {"Exam preparation"}}}) == json{{"written", 0}, {"failed", 1}});
  CHECK(app->items()[0]["error"].get<std::string>().find("matched") != std::string::npos);
  CHECK(app->new_articles().size() == 3U);

  auto last = app->job("notes.write", {{"note_id", note}, {"version_id", "ver_old"}, {"titles", {"X"}}});
  CHECK(last["error"]["code"] == "changed");
  last = app->job("notes.write", {{"note_id", note}, {"version_id", app->version(note)}, {"titles", json::array()}});
  CHECK(last["error"]["code"] == "invalid_input");

  static_cast<void>(app->done("notes.write", {{"note_id", note}, {"version_id", app->version(note)}, {"titles", {"A/B: C"}}}));
  CHECK(app->items()[0]["outcome"] == "failed");
  CHECK(app->items()[0]["error"].get<std::string>().find("file name") != std::string::npos);

  app->ollama->answer = [](const json&) { return "not JSON"; };
  static_cast<void>(app->done("notes.write", {{"note_id", note}, {"version_id", app->version(note)}, {"titles", {"Distribution"}}}));
  CHECK(app->items()[0]["outcome"] == "failed");
}

TEST_CASE("articles are added only as they were read", "[service]") {
  const auto app = App::open();
  static_cast<void>(app->write_articles());
  const auto articles = app->new_articles();
  REQUIRE(articles.size() == 2U);
  const auto& chains = articles[0];
  CHECK(chains["title"] == "Markov Chains");
  CHECK(chains["valid"] == true);
  CHECK(chains["is_update"] == false);
  CHECK(chains["problems"] == json::array());
  CHECK_FALSE(chains.contains("before"));
  CHECK(chains["markdown"].get<std::string>().find("The notes explain Markov Chains.") != std::string::npos);
  REQUIRE(chains["sources"].size() == 1U);
  CHECK(chains["sources"][0]["note_name"] == "Chains");
  CHECK(chains["sources"][0]["page_number"] == 1);
  CHECK(chains["markdown"].get<std::string>().find(
            "[^" + chains["sources"][0]["page_id"].get<std::string>() + "]") != std::string::npos);

  CHECK(app->add(chains, "wrong")["added"] == false);
  CHECK(app->add(chains, "")["added"] == false);
  // A file of the user's is never replaced, even with a token for its path.
  const fs::path path = chains["path"].get<std::string>();
  write(path, "my own notes");
  const auto blocked = app->new_articles()[0];
  CHECK(blocked["valid"] == false);
  CHECK(blocked["file_in_the_way"] == true);
  CHECK_FALSE(blocked.contains("token"));
  CHECK(app->add(chains, chains["token"])["added"] == false);
  CHECK(read(path) == "my own notes");
  fs::remove(path);

  // One failure doesn't stop the rest.
  const auto results = app->ok("articles.add", {{"items", {{{"proposal_id", "prop_nope"}, {"token", "x"}},
                                                           {{"proposal_id", chains["proposal_id"]}, {"token", chains["token"]}}}}})["results"];
  CHECK(results[0]["added"] == false);
  CHECK(results[0]["error"].is_string());
  CHECK(results[1]["added"] == true);
  CHECK_FALSE(results[1].contains("error"));
  CHECK(chains["markdown"] == read(path));
  CHECK(app->add(chains, chains["token"])["added"] == true);  // A repeated click.
  app->fails("articles.discard", {{"proposal_id", chains["proposal_id"]}}, "changed");
  app->fails("articles.discard", {{"proposal_id", "prop_nope"}}, "not_found");
  app->fails("articles.add", {{"items", {{{"proposal_id", 3}}}}}, "invalid_input");
}

TEST_CASE("an approval left by a failed write is picked up again", "[service]") {
  const auto app = App::open();
  static_cast<void>(app->write_articles());
  const auto article = app->new_articles()[0];
  // As when the write fails after approval, or `kc proposal approve` ran.
  kc::vault::VaultWriter(app->project).approve({article["proposal_id"]}, article["token"]);
  CHECK(app->new_articles()[0]["token"] == article["token"]);
  const auto token = article["token"].get<std::string>();
  SECTION("the same token applies it") { CHECK(app->add(article, token)["added"] == true); }
  SECTION("a wrong token does not") {
    CHECK(app->add(article, "wrong")["added"] == false);
    CHECK(app->add(article, token)["added"] == true);
  }
}

TEST_CASE("articles can be read, searched, and brought back", "[service]") {
  const auto app = App::open();
  const auto note = app->write_articles();
  const auto first = app->new_articles()[0];
  const auto id = app->add(first, first["token"])["article_id"].get<std::string>();
  auto article = app->ok("articles.read", {{"article_id", id}});
  CHECK(article["title"] == "Markov Chains");
  CHECK(article["markdown"] == first["markdown"]);

  const auto search = [&](const std::string& query) { return app->ok("articles.search", {{"query", query}})["results"]; };
  REQUIRE(search("mark").size() == 1U);  // Results appear while typing.
  CHECK(search("mark")[0]["article_id"] == id);
  CHECK(search("") == json::array());
  CHECK(search("  \"*( ") == json::array());
  CHECK(search("zebra") == json::array());

  // An update, then back to the first version.
  app->ollama->answer = [](const json& request) {
    auto answer = compile_answer(request);
    return answer.replace(answer.find("The notes explain"), 17U, "A revised text on");
  };
  static_cast<void>(app->ok("articles.discard", {{"proposal_id", app->new_articles()[0]["proposal_id"]}}));
  static_cast<void>(app->done("notes.write", {{"note_id", note}, {"version_id", app->version(note)}, {"titles", {"Markov Chains"}}}));
  const auto update = app->new_articles()[0];
  CHECK(update["is_update"] == true);
  CHECK(update["article_id"] == id);
  CHECK(update["before"] == first["markdown"]);
  CHECK(app->add(update, update["token"])["added"] == true);

  const auto revisions = app->ok("articles.history", {{"article_id", id}})["revisions"];
  REQUIRE(revisions.size() == 2U);
  CHECK(revisions[0]["current"] == true);
  CHECK(revisions[1]["current"] == false);
  CHECK(revisions[1]["restorable"] == true);
  const auto preview = app->ok("articles.restore_preview", {{"run_id", revisions[1]["run_id"]}});
  CHECK(preview["after"].get<std::string>().find("The notes explain") != std::string::npos);

  const fs::path path = article["path"].get<std::string>();
  write(path, read(path) + "\nMy own line.\n");
  app->fails("articles.restore", {{"run_id", revisions[1]["run_id"]}, {"token", preview["token"]}}, "changed");
  const auto fresh = app->ok("articles.restore_preview", {{"run_id", revisions[1]["run_id"]}});
  CHECK(app->ok("articles.restore", {{"run_id", revisions[1]["run_id"]}, {"token", fresh["token"]}}) == json::object());
  CHECK(read(path).find("The notes explain") != std::string::npos);
  // The whole file is replaced, as the preview showed.
  CHECK(fresh["before"].get<std::string>().find("My own line.") != std::string::npos);
  CHECK(fresh["after"] == read(path));

  // A file moved in Obsidian is found again.
  fs::create_directories(path.parent_path() / "Sorted");
  fs::rename(path, path.parent_path() / "Sorted" / "Chains.md");
  article = app->ok("articles.read", {{"article_id", id}});
  CHECK(article["path"].get<std::string>().ends_with("Sorted/Chains.md"));
  fs::remove(path.parent_path() / "Sorted" / "Chains.md");
  app->fails("articles.read", {{"article_id", id}}, "not_found");
  app->fails("articles.read", {{"article_id", "art_nope"}}, "not_found");
  app->fails("articles.history", {{"article_id", "art_nope"}}, "not_found");
  app->fails("articles.restore_preview", {{"run_id", "run_nope"}}, "not_found");
}

TEST_CASE("the only saved version can repair a missing or modified article", "[service]") {
  const auto app = App::open();
  static_cast<void>(app->write_articles());
  const auto proposal = app->new_articles()[0];
  const auto id = app->add(proposal, proposal["token"])["article_id"];
  const fs::path path = proposal["path"].get<std::string>();
  const auto original = read(path);
  SECTION("missing") {
    fs::remove(path);
    app->fails("articles.read", {{"article_id", id}}, "not_found");
  }
  SECTION("edited") { write(path, original + "\nPersonal notes\n"); }
  SECTION("invalid encoding") {
    write(path, std::string(1, static_cast<char>(0xff)));
    app->fails("articles.read", {{"article_id", id}}, "invalid_input");
    fs::rename(path, app->scratch.path() / "unreadable-backup");
  }
  const auto history = app->ok("articles.history", {{"article_id", id}})["revisions"];
  REQUIRE(history.size() == 1U);
  REQUIRE(history[0]["current"] == true);
  REQUIRE(history[0]["restorable"] == true);
  const auto run = history[0]["run_id"];
  const auto preview = app->ok("articles.restore_preview", {{"run_id", run}});
  CHECK(preview["after"] == original);
  CHECK(app->ok("articles.restore", {{"run_id", run}, {"token", preview["token"]}}) == json::object());
  CHECK(read(path) == original);
}

TEST_CASE("the vault check speaks plainly", "[service]") {
  const auto app = App::open();
  static_cast<void>(app->write_articles());
  const auto article = app->new_articles()[0];
  static_cast<void>(app->add(article, article["token"]));
  CHECK(app->ok("vault.check") == json{{"articles_checked", 1}, {"issues", json::array()}});

  const fs::path path = article["path"].get<std::string>();
  write(path, read(path) + "\nMy own line.\n");
  auto issues = app->ok("vault.check")["issues"];
  REQUIRE(issues.size() == 1U);
  CHECK(issues[0]["title"] == "Markov Chains");
  CHECK(issues[0]["message"] == "Search doesn't know your latest edits yet.");
  CHECK(issues[0]["fix"] == "Click Rebuild search.");
  CHECK(app->ok("vault.reindex") == json{{"reindexed", 1}, {"moved", 0}, {"skipped", 0}});
  CHECK(app->ok("vault.check")["issues"].empty());

  auto text = read(path);
  text.replace(text.find("The notes explain"), 3U, "Our");
  write(path, text);
  for (const auto& issue : app->ok("vault.check")["issues"]) {
    CHECK(issue["message"] != "Something is wrong with this file.");
    CHECK(issue["message"].get<std::string>().find("kc ") == std::string::npos);
  }
  fs::remove(path);
  CHECK(app->ok("vault.check")["issues"].dump().find("isn't in the vault anymore") != std::string::npos);
}
