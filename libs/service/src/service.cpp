#include "kc/service/service.hpp"

#include "methods.hpp"

#include "kc/domain/path.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <array>
#include <exception>

namespace kc::service {
namespace {

/// `failure` starts the message when no better explanation exists.
struct Call {
  std::string_view method;
  Json (*handler)(const Request&);
  std::string_view failure;
};

constexpr std::array calls{
    Call{"project.open", open_project, "The project couldn't be opened."},
    Call{"project.status", project_status, "The project couldn't be read."},
    Call{"project.health", project_health, "The check couldn't be finished."},
    Call{"project.settings", project_settings, "The settings couldn't be read."},
    Call{"project.save_settings", save_settings, "The settings couldn't be saved."},
    Call{"project.release_models", release_models, "The models couldn't be unloaded."},
    Call{"notes.import", import_notes, "The notes couldn't be added."},
    Call{"notes.pages", note_pages, "These notes couldn't be opened."},
    Call{"notes.save_page", save_page, "The page couldn't be saved."},
    Call{"notes.concepts", note_concepts, "The concepts couldn't be read."},
    Call{"page.show", show_page, "The page couldn't be opened."},
    Call{"articles.new", new_articles, "The new articles couldn't be read."},
    Call{"articles.add", add_articles, "The articles couldn't be added."},
    Call{"articles.discard", discard_article, "The article couldn't be discarded."},
    Call{"articles.read", read_article, "The article couldn't be opened."},
    Call{"articles.search", search_articles, "The search couldn't be finished."},
    Call{"articles.history", article_history, "The earlier versions couldn't be read."},
    Call{"articles.restore_preview", restore_preview, "This version couldn't be opened."},
    Call{"articles.restore", restore_article, "This version couldn't be brought back."},
    Call{"vault.check", check_vault, "The vault couldn't be checked."},
    Call{"vault.reindex", reindex_vault, "The search index couldn't be updated."},
};

struct Job {
  std::string_view method;
  Json (*handler)(const Request&, const Emit&);
  std::string_view failure;
};

constexpr std::array jobs{
    Job{"notes.read", read_note, "These notes couldn't be read."},
    Job{"notes.suggest", suggest_pages, "The pages couldn't be transcribed."},
    Job{"notes.find_concepts", find_concepts, "The concepts couldn't be found."},
    Job{"notes.write", write_articles, "The articles couldn't be written."},
};

ServiceError bad_request(const std::string& detail) {
  return {Code::invalid_input, "The app sent a request the engine doesn't understand.", detail};
}

struct ParsedRequest {
  std::string method;
  std::filesystem::path folder;
  Json params;
};

ParsedRequest parse_request(const std::string_view text) {
  const auto document = Json::parse(text, nullptr, false);
  if (!document.is_object()) throw bad_request("the request is not a JSON object");
  const auto field = [&](const char* name) {
    if (!document.contains(name) || !document[name].is_string() ||
        document[name].get_ref<const std::string&>().empty()) {
      throw bad_request(std::string(name) + " must be nonempty text");
    }
    return document[name].get<std::string>();
  };
  ParsedRequest request{.method = field("method"),
                        .folder = domain::path_from_utf8(field("project")),
                        .params = document.value("params", Json::object())};
  if (request.params.is_null()) request.params = Json::object();
  if (!request.folder.is_absolute()) throw bad_request("project must be an absolute path");
  if (!request.params.is_object()) throw bad_request("params must be an object");
  return request;
}

/// Text from old files may hold broken UTF-8; show a mark instead of failing.
std::string serialize(const Json& document) {
  return document.dump(-1, ' ', false, Json::error_handler_t::replace);
}

/// Any address inside this library or executable.
void image_marker() {}

}  // namespace

Service::Service(Dependencies dependencies) : dependencies_(std::move(dependencies)) {
  if (!dependencies_.http) dependencies_.http = std::make_shared<models::CurlHttpClient>();
}

std::string Service::call(const std::string_view request) const noexcept {
  try {
    std::string_view failure = "The request couldn't be answered.";
    try {
      auto parsed = parse_request(request);
      const auto found = std::ranges::find(calls, parsed.method, &Call::method);
      if (found == calls.end()) throw bad_request("unknown method " + parsed.method);
      failure = found->failure;
      return serialize({{"ok", true},
                        {"result", found->handler({parsed.folder, std::move(parsed.params), dependencies_})}});
    } catch (...) {
      return serialize({{"ok", false}, {"error", error_json(translate(std::current_exception(), failure))}});
    }
  } catch (...) {
    return {};  // Only memory exhaustion gets here; kc_service_call handles it.
  }
}

bool Service::run(const std::string_view method, const std::string_view request, const Emit& emit) const {
  std::string_view failure = "The work couldn't be started.";
  Json last;
  bool finished = false;
  try {
    auto parsed = parse_request(request);
    const auto found = std::ranges::find(jobs, method, &Job::method);
    if (found == jobs.end()) throw bad_request("unknown job " + std::string(method));
    if (parsed.method != method) throw bad_request("the request is for " + parsed.method);
    failure = found->failure;
    last = {{"event", "done"},
            {"result", found->handler({parsed.folder, std::move(parsed.params), dependencies_}, emit)}};
    finished = true;
  } catch (...) {
    last = {{"event", "error"}, {"error", error_json(translate(std::current_exception(), failure))}};
  }
  emit(last);
  return finished;
}

std::filesystem::path bundled_migrations() {
  // Contents/Frameworks/libkc_service.dylib and Contents/Helpers/kc-worker are
  // both one folder away from Contents/Resources.
  Dl_info image{};
  if (dladdr(reinterpret_cast<const void*>(&image_marker), &image) != 0 && image.dli_fname != nullptr) {
    std::error_code error;
    const auto file = std::filesystem::weakly_canonical(image.dli_fname, error);
    const auto bundled = file.parent_path().parent_path() / "Resources" / "migrations";
    if (!error && std::filesystem::is_directory(bundled, error)) return bundled;
  }
  return KC_SOURCE_MIGRATIONS_DIR;
}

std::filesystem::path Request::migrations() const {
  return dependencies.migrations ? *dependencies.migrations : bundled_migrations();
}

Project Request::project() const {
  auto loaded = load_project(folder);
  require_current_schema(loaded, migrations());
  return loaded;
}

std::string Request::text(const char* name) const {
  const auto found = params.find(name);
  if (found == params.end() || !found->is_string()) {
    throw bad_request(std::string(name) + " must be text");
  }
  return found->get<std::string>();
}

bool Request::flag(const char* name) const {
  const auto found = params.find(name);
  if (found == params.end() || found->is_null()) return false;
  if (!found->is_boolean()) throw bad_request(std::string(name) + " must be true or false");
  return found->get<bool>();
}

std::uint32_t Request::number(const char* name) const {
  const auto found = params.find(name);
  if (found == params.end() || !found->is_number_integer() || found->get<std::int64_t>() < 1 ||
      found->get<std::int64_t>() > INT32_MAX) {
    throw bad_request(std::string(name) + " must be a positive whole number");
  }
  return found->get<std::uint32_t>();
}

std::vector<std::string> Request::texts(const char* name) const {
  const auto found = params.find(name);
  if (found == params.end() || !found->is_array() ||
      !std::ranges::all_of(*found, [](const Json& item) { return item.is_string(); })) {
    throw bad_request(std::string(name) + " must be a list of texts");
  }
  return found->get<std::vector<std::string>>();
}

}  // namespace kc::service
