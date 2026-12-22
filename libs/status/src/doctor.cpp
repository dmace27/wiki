#include "kc/status/doctor.hpp"

#include "project_state.hpp"

#include "kc/domain/path.hpp"
#include "kc/storage/database.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace kc::status {
namespace {

/// Runs a version probe with stdout and stderr discarded. Tools such as
/// `pdftoppm -v` print to stderr, which would clutter the doctor report.
class QuietCommandRunner final : public extraction::CommandRunner {
 public:
  [[nodiscard]] int run(const std::string_view executable,
                        const std::vector<std::string>& arguments) override {
#if defined(_WIN32)
    return extraction::LocalCommandRunner().run(executable, arguments);
#else
    auto executable_string = std::string(executable);
    std::vector<char*> argv;
    argv.reserve(arguments.size() + 2U);
    argv.push_back(executable_string.data());
    for (const auto& argument : arguments) argv.push_back(const_cast<char*>(argument.c_str()));
    argv.push_back(nullptr);

    const auto process = fork();
    if (process < 0) return 126;
    if (process == 0) {
      const auto null_output = open("/dev/null", O_WRONLY);
      if (null_output >= 0) {
        static_cast<void>(dup2(null_output, STDOUT_FILENO));
        static_cast<void>(dup2(null_output, STDERR_FILENO));
        close(null_output);
      }
      execvp(executable_string.c_str(), argv.data());
      // 127 is the shell convention for "command not found".
      _exit(errno == ENOENT ? 127 : 126);
    }
    int status = 0;
    while (waitpid(process, &status, 0) < 0) {
      if (errno != EINTR) return 126;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 126;
#endif
  }
};

/// Collects checks in order so the report reads top to bottom.
class Report {
 public:
  /// Record a passed check.
  void ok(std::string name, const CheckCategory category, std::string detail) {
    add(std::move(name), category, CheckOutcome::ok, std::move(detail), {});
  }
  /// Record a problem that does not stop the pipeline.
  void warn(std::string name, const CheckCategory category, std::string detail,
            std::string hint) {
    add(std::move(name), category, CheckOutcome::warning, std::move(detail), std::move(hint));
  }
  /// Record a problem that stops part of the pipeline.
  void fail(std::string name, const CheckCategory category, std::string detail,
            std::string hint) {
    add(std::move(name), category, CheckOutcome::failed, std::move(detail), std::move(hint));
  }
  /// Record a check that could not run because an earlier check failed.
  void skip(std::string name, const CheckCategory category, std::string reason) {
    add(std::move(name), category, CheckOutcome::skipped, std::move(reason), {});
  }
  /// Hand over the collected checks.
  [[nodiscard]] DoctorReport finish() && { return {std::move(checks_)}; }

 private:
  void add(std::string name, const CheckCategory category, const CheckOutcome outcome,
           std::string detail, std::string hint) {
    checks_.push_back({.name = std::move(name), .category = category, .outcome = outcome,
                       .detail = std::move(detail), .hint = std::move(hint)});
  }
  std::vector<DoctorCheck> checks_;
};

/// Describe a probe's exit status in words a user can act on.
std::string describe_exit(const std::string_view program, const int status) {
  if (status == 127) return std::string(program) + " was not found on PATH";
  return std::string(program) + " exited with status " + std::to_string(status);
}

/// Every configured directory must exist and be writable by this user.
void check_paths(Report& report, const detail::LoadedProject& project) {
  const auto& paths = project.config.paths;
  std::vector<std::string> problems;
  for (const auto& [label, relative] :
       {std::pair{"sources", paths.sources}, std::pair{"vault", paths.vault},
        std::pair{"cache", paths.cache}}) {
    const auto directory = project.root / relative;
    std::error_code error;
    if (!std::filesystem::is_directory(directory, error)) {
      problems.push_back(std::string(label) + " directory " + domain::path_to_utf8(relative) +
                         " is missing");
#if !defined(_WIN32)
    } else if (access(directory.c_str(), W_OK) != 0) {
      problems.push_back(std::string(label) + " directory " + domain::path_to_utf8(relative) +
                         " is not writable");
#endif
    }
  }
  if (problems.empty()) {
    report.ok("paths", CheckCategory::project,
              "sources, vault (" + domain::path_to_utf8(paths.vault) +
                  "), and cache directories are writable");
    return;
  }
  std::string detail = problems.front();
  for (std::size_t index = 1; index < problems.size(); ++index) detail += "; " + problems[index];
  report.fail("paths", CheckCategory::project, detail,
              "run 'kc init' to recreate missing directories, or fix their permissions");
}

/// Highest migration number shipped with this build, from NNN_name.sql files.
std::optional<std::int64_t> latest_migration(const std::filesystem::path& directory) {
  std::error_code error;
  if (!std::filesystem::is_directory(directory, error)) return std::nullopt;
  std::optional<std::int64_t> latest;
  for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
    const auto name = entry.path().filename().string();
    if (entry.path().extension() != ".sql") continue;
    std::int64_t version = 0;
    const auto [end, parse_error] = std::from_chars(name.data(), name.data() + name.size(), version);
    if (parse_error == std::errc{} && end != name.data()) {
      latest = std::max(latest.value_or(0), version);
    }
  }
  return latest;
}

/// Results of the state checks that later checks depend on.
struct StateFacts {
  bool readable{false};
  std::size_t handwritten_sources{0};
  RecoveryWork recovery;
};

/// Open the database read-only, check its integrity and schema version, and
/// gather facts for the OCR and recovery checks.
StateFacts check_state(Report& report, const detail::LoadedProject& project,
                       const std::optional<std::filesystem::path>& migrations) {
  StateFacts facts;
  // Once "sqlite" has passed, a later query failure belongs to "schema".
  bool sqlite_passed = false;
  try {
    auto database = detail::open_state_read_only(project);
    const auto integrity = database.scalar_text("PRAGMA quick_check");
    if (integrity != "ok") {
      report.fail("sqlite", CheckCategory::state, "integrity check reported: " + integrity,
                  "restore the state database from a backup");
      report.skip("schema", CheckCategory::project, "state database failed its integrity check");
      return facts;
    }
    report.ok("sqlite", CheckCategory::state,
              domain::path_to_utf8(project.config.paths.state) + " passed an integrity check");
    sqlite_passed = true;

    const auto applied = database.scalar_integer(
        "SELECT COALESCE(MAX(version), 0) FROM schema_migrations");
    const auto expected = migrations ? latest_migration(*migrations) : std::nullopt;
    if (!expected) {
      report.warn("schema", CheckCategory::project,
                  "schema version " + std::to_string(applied) +
                      "; this build's migrations were not found to compare",
                  "reinstall kc with 'cmake --install' so share/kc/migrations sits beside its bin directory");
    } else if (applied < *expected) {
      report.fail("schema", CheckCategory::project,
                  "schema version " + std::to_string(applied) + " is older than " +
                      std::to_string(*expected),
                  "run 'kc init' to apply the missing migrations");
    } else if (applied > *expected) {
      report.fail("schema", CheckCategory::project,
                  "schema version " + std::to_string(applied) +
                      " is newer than this kc build supports (" + std::to_string(*expected) + ")",
                  "use the newer kc build that last opened this project");
    } else {
      report.ok("schema", CheckCategory::project,
                "schema version " + std::to_string(applied) + " is current");
    }

    facts.handwritten_sources = static_cast<std::size_t>(database.scalar_integer(
        "SELECT COUNT(*) FROM sources WHERE handwritten = 1 AND archived_at IS NULL"));
    facts.recovery = detail::inspect_recovery_work(project, database);
    facts.readable = true;
  } catch (const StatusError& error) {
    report.fail("sqlite", CheckCategory::state, error.what(),
                error.kind() == StatusErrorKind::invalid_project
                    ? "run 'kc init' to create the state database"
                    : "check the file's permissions, or restore it from a backup");
    report.skip("schema", CheckCategory::project, "state database could not be read");
  } catch (const storage::StorageError& error) {
    if (sqlite_passed) {
      // The file opens, but expected tables are missing: an old or foreign schema.
      report.fail("schema", CheckCategory::project, error.what(),
                  "run 'kc init' to upgrade the project");
    } else {
      report.fail("sqlite", CheckCategory::state, error.what(),
                  "check the file's permissions, or restore it from a backup");
      report.skip("schema", CheckCategory::project, "state database could not be read");
    }
  }
  return facts;
}

/// Extraction renders and reads PDFs through these two Poppler programs.
void check_poppler(Report& report, extraction::CommandRunner& commands) {
  std::vector<std::string> problems;
  for (const auto* program : {"pdftoppm", "pdftotext"}) {
    const auto status = commands.run(program, {"-v"});
    if (status != 0) problems.push_back(describe_exit(program, status));
  }
  if (problems.empty()) {
    report.ok("poppler", CheckCategory::external, "pdftoppm and pdftotext are available");
    return;
  }
  report.fail("poppler", CheckCategory::external,
              problems.size() == 1U ? problems.front() : problems.front() + "; " + problems.back(),
              "install Poppler (for example 'brew install poppler'); PDF extraction needs it");
}

/// Check the configured OCR engine and, separately, the handwriting engine.
void check_ocr(Report& report, const domain::OcrConfig& ocr,
               extraction::CommandRunner& commands, const StateFacts& facts) {
  if (ocr.default_provider == "tesseract") {
    const auto status = commands.run("tesseract", {"--version"});
    if (status == 0) {
      report.ok("ocr", CheckCategory::external,
                "tesseract is available (language " + ocr.language + ")");
    } else {
      report.fail("ocr", CheckCategory::external, describe_exit("tesseract", status),
                  "install Tesseract (for example 'brew install tesseract'), or set "
                  "providers.ocr.default in kc.json");
    }
  } else {
    try {
      static_cast<void>(extraction::make_local_ocr_provider(ocr.default_provider, ocr.language));
      report.ok("ocr", CheckCategory::external, ocr.default_provider + " is available");
    } catch (const extraction::AdapterError& error) {
      report.fail("ocr", CheckCategory::external, error.what(),
                  "set providers.ocr.default in kc.json to an available engine");
    }
  }

  if (extraction::make_handwriting_ocr_provider(ocr.language) != nullptr) {
    report.ok("handwriting_ocr", CheckCategory::external,
              "Apple Vision is available for 'kc import --handwritten' sources");
  } else if (facts.handwritten_sources != 0U) {
    // Handwritten sources never fall back to a weaker engine, so they cannot
    // be extracted on this machine at all.
    report.fail("handwriting_ocr", CheckCategory::external,
                "Apple Vision is unavailable, but " +
                    std::to_string(facts.handwritten_sources) + " handwritten source(s) need it",
                "extract handwritten sources on macOS 13 or later");
  } else {
    report.warn("handwriting_ocr", CheckCategory::external,
                "Apple Vision is unavailable, so 'kc import --handwritten' cannot be extracted",
                "use macOS 13 or later for handwritten notes");
  }
}

/// What Ollama said about one model.
enum class ModelProbe { installed, missing, http_error, unreachable };

struct ModelProbeResult {
  ModelProbe outcome{ModelProbe::unreachable};
  /// HTTP status for `http_error`, or the transport error for `unreachable`.
  std::string detail;
};

/// Ask Ollama whether a model is pulled. `/api/show` answers quickly without
/// loading the model into memory, and a short timeout makes a stopped server
/// fail the check instead of hanging it.
ModelProbeResult probe_model(models::HttpClient& http, const std::string& base_url,
                             const std::string& model) {
  try {
    const auto response = http.post_json({.url = base_url + "/api/show",
                                          .json_body = nlohmann::json{{"model", model}}.dump(),
                                          .timeout_seconds = 5});
    if (response.status_code >= 200 && response.status_code < 300) {
      return {ModelProbe::installed, {}};
    }
    if (response.status_code == 404) return {ModelProbe::missing, {}};
    return {ModelProbe::http_error, std::to_string(response.status_code)};
  } catch (const models::HttpError& error) {
    return {ModelProbe::unreachable, error.what()};
  }
}

/// Check the compile model, then the vision model that suggests page
/// transcriptions. Only compile needs the first, so a missing compile model
/// fails; suggestions are optional, so a missing vision model only warns.
void check_models(Report& report, const domain::LlmConfig& llm, models::HttpClient& http) {
  if (llm.default_provider != "ollama") {
    report.fail("model", CheckCategory::external,
                "unsupported language model provider: " + llm.default_provider,
                "set providers.llm.default to \"ollama\" in kc.json");
    report.skip("vision_model", CheckCategory::external,
                "suggestions need the ollama provider");
    return;
  }
  auto base_url = llm.ollama.base_url;
  while (base_url.ends_with('/')) base_url.pop_back();

  const auto& model = llm.ollama.model;
  const auto compile = probe_model(http, base_url, model);
  switch (compile.outcome) {
    case ModelProbe::installed:
      report.ok("model", CheckCategory::external, "Ollama at " + base_url + " has " + model);
      break;
    case ModelProbe::missing:
      report.fail("model", CheckCategory::external,
                  "Ollama at " + base_url + " does not have " + model,
                  "run 'ollama pull " + model + "', or change providers.llm.ollama.model");
      break;
    case ModelProbe::http_error:
      report.fail("model", CheckCategory::external,
                  "Ollama at " + base_url + " returned HTTP " + compile.detail,
                  "check the Ollama server log");
      break;
    case ModelProbe::unreachable:
      report.fail("model", CheckCategory::external,
                  "could not reach Ollama at " + base_url + ": " + compile.detail,
                  "start Ollama (for example 'ollama serve'), or fix providers.llm.ollama.base_url");
      // Asking again would only wait for the same timeout.
      report.skip("vision_model", CheckCategory::external,
                  "Ollama at " + base_url + " could not be reached");
      return;
  }

  const auto& vision_model = llm.ollama.vision_model;
  const auto vision = vision_model == model ? compile : probe_model(http, base_url, vision_model);
  switch (vision.outcome) {
    case ModelProbe::installed:
      report.ok("vision_model", CheckCategory::external,
                "Ollama at " + base_url + " has " + vision_model + " for page suggestions");
      break;
    case ModelProbe::missing:
      report.warn("vision_model", CheckCategory::external,
                  "Ollama at " + base_url + " does not have " + vision_model +
                      ", so 'kc review extraction --suggest-dir' cannot run",
                  "run 'ollama pull " + vision_model +
                      "', or change providers.llm.ollama.vision_model");
      break;
    case ModelProbe::http_error:
      report.warn("vision_model", CheckCategory::external,
                  "Ollama at " + base_url + " returned HTTP " + vision.detail + " for " +
                      vision_model,
                  "check the Ollama server log");
      break;
    case ModelProbe::unreachable:
      report.warn("vision_model", CheckCategory::external,
                  "could not reach Ollama at " + base_url + ": " + vision.detail,
                  "start Ollama (for example 'ollama serve'), or fix providers.llm.ollama.base_url");
      break;
  }
}

void check_recovery(Report& report, const StateFacts& facts) {
  if (!facts.readable) {
    report.skip("recovery", CheckCategory::state, "state database could not be read");
    return;
  }
  if (!facts.recovery.any()) {
    report.ok("recovery", CheckCategory::state, "no interrupted work");
    return;
  }
  // A warning, not a failure: the next state-changing command recovers this
  // work automatically. A running extraction may also be genuinely active.
  report.warn("recovery", CheckCategory::state,
              std::to_string(facts.recovery.interrupted_operations) +
                  " interrupted vault operation(s) and " +
                  std::to_string(facts.recovery.running_extractions) +
                  " extraction run(s) marked running",
              "run 'kc recover' once no other kc command is running");
}

}  // namespace

int DoctorReport::exit_code() const noexcept {
  int code = 0;
  for (const auto& check : checks) {
    if (check.outcome != CheckOutcome::failed) continue;
    const int check_code = check.category == CheckCategory::state      ? 6
                           : check.category == CheckCategory::external ? 4
                                                                        : 2;
    code = std::max(code, check_code);
  }
  return code;
}

DoctorReport run_doctor(const DoctorOptions& options) {
  Report report;
  const auto commands = options.probes.commands ? options.probes.commands
                                                : std::make_shared<QuietCommandRunner>();
  const auto http = options.probes.http ? options.probes.http
                                        : std::make_shared<models::CurlHttpClient>();

  std::optional<detail::LoadedProject> project;
  try {
    project = detail::load_project(options.project_root);
    report.ok("config", CheckCategory::project, "kc.json is valid");
  } catch (const StatusError& error) {
    report.fail("config", CheckCategory::project, error.what(),
                "run 'kc init' in the project folder, or fix kc.json");
  }

  StateFacts facts;
  if (project) {
    check_paths(report, *project);
    facts = check_state(report, *project, options.migration_directory);
  } else {
    for (const auto* name : {"paths", "sqlite", "schema"}) {
      report.skip(name, CheckCategory::project, "no valid kc.json");
    }
  }

  // Tool checks still help before 'kc init', so they fall back to defaults.
  const auto providers = project ? project->config.providers : domain::ProviderConfig{};
  check_poppler(report, *commands);
  check_ocr(report, providers.ocr, *commands, facts);
  check_models(report, providers.llm, *http);
  if (project) {
    check_recovery(report, facts);
  } else {
    report.skip("recovery", CheckCategory::state, "no valid kc.json");
  }
  return std::move(report).finish();
}

std::string_view to_string(const CheckOutcome value) {
  switch (value) {
    case CheckOutcome::ok: return "ok";
    case CheckOutcome::warning: return "warning";
    case CheckOutcome::failed: return "failed";
    case CheckOutcome::skipped: return "skipped";
  }
  return "unknown";
}

}  // namespace kc::status
