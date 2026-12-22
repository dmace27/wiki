#include "kc/compiler/compiler.hpp"
#include "kc/domain/json.hpp"
#include "kc/domain/path.hpp"
#include "kc/extraction/extractor.hpp"
#include "kc/import/sha256.hpp"
#include "kc/import/source_importer.hpp"
#include "kc/models/ollama_language_model.hpp"
#include "kc/models/page_transcription.hpp"
#include "kc/review/review_service.hpp"
#include "kc/search/search_index.hpp"
#include "kc/status/doctor.hpp"
#include "kc/status/project_status.hpp"
#include "kc/storage/migration_location.hpp"
#include "kc/storage/project_initializer.hpp"
#include "kc/vault/vault_writer.hpp"
#include "kc/vault/preview.hpp"
#include "vault_commands.hpp"

#include <CLI/CLI.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

/// Locate SQL migrations for this executable: `share/kc/migrations` beside an
/// installed `bin/kc` (found even when `kc` runs through PATH or a symlink), or
/// the source tree's `migrations/` for a development build.
std::filesystem::path migration_directory(const char* argv0) {
  return kc::storage::resolve_migration_directory(
      kc::storage::running_executable_path(argv0), KC_MIGRATIONS_FROM_BINDIR,
      KC_SOURCE_MIGRATIONS_DIR);
}

/// Build the stable machine-readable response for a successful `kc init`.
nlohmann::json success_json(const kc::storage::InitResult& result) {
  return {
      {"ok", true},
      {"command", "init"},
      {"result",
       {{"project_id", result.config.project_id.value},
        {"created", result.created},
        {"config_path", result.config_path.string()},
        {"state_path", result.state_path.string()},
        {"applied_migrations", result.applied_migrations}}}};
}

/// Build the common machine-readable error shape required by the CLI contract.
nlohmann::json error_json(const std::string_view command, const std::string_view code,
                          const std::string_view message) {
  return {{"ok", false},
          {"command", command},
          {"error", {{"code", code}, {"message", message}}}};
}

/// Find the closest initialized project, starting at the current directory.
std::optional<std::filesystem::path> find_project_root(
    std::filesystem::path directory) {
  directory = std::filesystem::absolute(std::move(directory)).lexically_normal();
  while (true) {
    if (std::filesystem::is_regular_file(directory / "kc.json")) {
      return directory;
    }
    const auto parent = directory.parent_path();
    if (parent == directory) {
      return std::nullopt;
    }
    directory = parent;
  }
}

/// Keep single-file and batch diagnostics consistent with the CLI exit contract.
int import_exit_code(const kc::source_import::ImportErrorKind kind) {
  using Kind = kc::source_import::ImportErrorKind;
  return kind == Kind::state_error ? 6 : (kind == Kind::unavailable_input ? 3 : 2);
}

std::string_view import_error_code(const kc::source_import::ImportErrorKind kind) {
  using Kind = kc::source_import::ImportErrorKind;
  return kind == Kind::state_error ? "state_error"
                                 : (kind == Kind::unavailable_input ? "source_unavailable"
                                                                   : "invalid_import");
}

/// Every input gets an ordered result, even when earlier files have committed
/// and a later file fails. `sources` remains a convenient list of successes.
nlohmann::json import_results_json(
    const std::vector<kc::source_import::ImportFileResult>& results) {
  auto imported = nlohmann::json::array();
  auto files = nlohmann::json::array();
  bool failed = false;
  for (const auto& file : results) {
    if (file.failure) {
      failed = true;
      files.push_back({{"input_path", file.input_path.generic_string()},
                       {"ok", false},
                       {"error", {{"code", import_error_code(file.failure->kind)},
                                  {"message", file.failure->message}}}});
      continue;
    }
    const auto& result = *file.result;
    const auto outcome = result.source_created ? "new_source"
                         : (!result.version_created ? "unchanged" : "new_revision");
    nlohmann::json item{
        {"source_id", result.source.source_id.value},
        {"source_version_id", result.version.source_version_id.value},
        {"display_name", result.source.display_name},
        {"original_filename", result.version.original_filename},
        {"source_kind", kc::domain::to_string(result.source.source_kind)},
        {"handwritten", result.source.handwritten},
        {"sha256", result.version.sha256},
        {"stored_path", result.version.stored_path.generic_string()},
        {"media_type", result.version.media_type},
        {"byte_size", result.version.byte_size},
        {"outcome", outcome},
        {"source_created", result.source_created},
        {"version_created", result.version_created},
        {"deduplicated", result.deduplicated},
        {"restored", result.restored},
        {"handwriting_app_producer", result.handwriting_app_producer
                                         ? nlohmann::json(*result.handwriting_app_producer)
                                         : nlohmann::json(nullptr)}};
    imported.push_back(item);
    files.push_back({{"input_path", file.input_path.generic_string()},
                     {"ok", true}, {"result", std::move(item)}});
  }
  const auto partial = failed && !imported.empty();
  nlohmann::json document{
      {"ok", !failed}, {"command", "import"},
      {"result", {{"sources", std::move(imported)}, {"files", std::move(files)},
                  {"partial_success", partial}}}};
  if (failed) {
    document["error"] = {{"code", partial ? "partial_import" : "import_failed"},
                         {"message", "One or more files failed; see result.files. "
                                     "Successful imports remain committed."}};
  }
  return document;
}

/// Build the machine-readable page extraction result.
nlohmann::json extraction_success_json(
    const kc::extraction::ExtractionResult& result) {
  auto pages = nlohmann::json::array();
  for (const auto& page : result.pages) {
    nlohmann::json image_path = nullptr;
    if (page.image_path) {
      image_path = page.image_path->generic_string();
    }
    pages.push_back(
        {{"page_id", page.page_id.value},
         {"page_number", page.page_number},
         {"image_path", std::move(image_path)},
         {"text", page.text},
         {"text_status", kc::domain::to_string(page.text_status)},
         {"extraction_method", kc::domain::to_string(page.extraction_method)},
         {"force_ocr", page.force_ocr},
         {"needs_review", kc::domain::needs_extraction_review(
                              page.text_status, page.require_review)}});
  }
  return {
      {"ok", true},
      {"command", "extract"},
      {"result",
       {{"source_id", result.source_id.value},
        {"source_version_id", result.source_version_id.value},
        {"run_id", result.run_id.value.empty()
                       ? nlohmann::json(nullptr)
                       : nlohmann::json(result.run_id.value)},
        {"page_count", result.pages.size()},
        {"failed_pages", result.failed_pages},
        {"retried_pages", result.retried_pages},
        {"reused", result.reused},
        {"pages", std::move(pages)}}}};
}

/// Report durable failed page rows while retaining the CLI error contract.
nlohmann::json extraction_failure_json(
    const kc::extraction::ExtractionResult& result) {
  return {
      {"ok", false},
      {"command", "extract"},
      {"error",
       {{"code", "ocr_failed"},
        {"message", result.ocr_error.empty()
                        ? "OCR failed or produced unusable text for one or more pages"
                        : result.ocr_error},
        {"source_id", result.source_id.value},
        {"source_version_id", result.source_version_id.value},
        {"failed_pages", result.failed_pages},
        {"retried_pages", result.retried_pages},
        {"page_count", result.pages.size()}}}};
}

/// Quote a path for a copyable terminal command without interpreting it.
/// Native macOS/Linux workflows use POSIX shells; apostrophes remain literal.
std::string terminal_argument(std::string_view value) {
  std::string result{"'"};
  for (const auto character : value) {
    if (character == '\'') {
#if defined(_WIN32)
      result += "''";  // PowerShell literal single-quoted string.
#else
      result += "'\\''";  // Close/reopen the POSIX single-quoted string.
#endif
    }
    else result.push_back(character);
  }
  return result + "'";
}

std::string project_command(const std::filesystem::path& project) {
  return "kc --project " + terminal_argument(kc::domain::path_to_utf8(std::filesystem::absolute(project)));
}

/// Serialize extraction evidence without separating image, text, and status.
nlohmann::json extraction_review_success_json(
    const kc::review::ExtractionReview& review,
    const std::optional<kc::review::PageCorrectionResult>& correction,
    const std::optional<std::uint32_t> selected_page,
    const std::filesystem::path& project_root) {
  auto pages = nlohmann::json::array();
  for (const auto& page : review.pages) {
    if (selected_page && page.page_number != *selected_page) {
      continue;
    }
    nlohmann::json image_path = nullptr;
    if (page.image_path) {
      image_path = page.image_path->generic_string();
    }
    pages.push_back({{"page_id", page.page_id.value},
                     {"page_number", page.page_number},
                     {"image_path", std::move(image_path)},
                     {"image_absolute_path", page.image_path ? nlohmann::json(kc::domain::path_to_utf8(std::filesystem::absolute(project_root / *page.image_path))) : nlohmann::json(nullptr)},
                     {"open_image_command", page.image_path ? nlohmann::json(project_command(project_root) + " review extraction " + review.source_id.value + " --page " + std::to_string(page.page_number) + " --open-image") : nlohmann::json(nullptr)},
                     {"text", page.text},
                     {"text_status", kc::domain::to_string(page.text_status)},
                     {"extraction_method", kc::domain::to_string(page.extraction_method)},
                     {"needs_review", kc::domain::needs_extraction_review(
                                          page.text_status, page.require_review)}});
  }

  nlohmann::json corrected = nullptr;
  if (correction) {
    corrected = {{"page_id", correction->page_id.value},
                 {"page_number", correction->page_number},
                 {"text_sha256", correction->text_sha256},
                 {"previous_page_id", correction->previous_page_id ? nlohmann::json(correction->previous_page_id->value) : nlohmann::json(nullptr)}};
  }
  return {{"ok", true},
          {"command", "review extraction"},
          {"result",
           {{"source_id", review.source_id.value},
            {"source_version_id", review.source_version_id.value},
            {"display_name", review.display_name},
            {"source_kind", kc::domain::to_string(review.source_kind)},
            {"corrected", std::move(corrected)},
            {"pages", std::move(pages)}}}};
}

/// Serialize compact proposal metadata shared by list and show output.
nlohmann::json proposal_summary_json(
    const kc::review::ProposalSummary& summary) {
  nlohmann::json article_id = nullptr;
  nlohmann::json reviewed_at = nullptr;
  nlohmann::json review_reason = nullptr;
  if (summary.article_id) {
    article_id = summary.article_id->value;
  }
  if (summary.reviewed_at) {
    reviewed_at = *summary.reviewed_at;
  }
  if (summary.review_reason) {
    review_reason = *summary.review_reason;
  }
  return {{"proposal_id", summary.proposal_id.value},
          {"article_id", std::move(article_id)},
          {"operation", kc::domain::to_string(summary.operation)},
          {"status", kc::domain::to_string(summary.status)},
          {"title", summary.title},
          {"created_at", summary.created_at},
          {"reviewed_at", std::move(reviewed_at)},
          {"review_reason", std::move(review_reason)}};
}

/// Build the machine-readable proposal list used by scripts and future UI.
nlohmann::json proposal_list_success_json(
    const std::vector<kc::review::ProposalSummary>& proposals) {
  auto items = nlohmann::json::array();
  for (const auto& proposal : proposals) {
    items.push_back(proposal_summary_json(proposal));
  }
  return {{"ok", true},
          {"command", "proposal list"},
          {"result", {{"proposals", std::move(items)}}}};
}

/// Include complete extracted source evidence beside normalized citations.
nlohmann::json proposal_review_success_json(
    const kc::review::ProposalReview& review) {
  auto evidence = nlohmann::json::array();
  for (const auto& item : review.citation_evidence) {
    nlohmann::json image_path = nullptr;
    if (item.image_path) {
      image_path = item.image_path->generic_string();
    }
    evidence.push_back(
        {{"section_key", item.section_key},
         {"block_index", item.block_index},
         {"citation",
          {{"page_id", item.citation.page_id.value},
           {"start_char", item.citation.start_char},
           {"end_char", item.citation.end_char},
           {"quote", item.citation.quote}}},
         {"source_id", item.source_id.value},
         {"source_name", item.source_name},
         {"source_kind", kc::domain::to_string(item.source_kind)},
         {"source_version_id", item.source_version_id.value},
         {"page_number", item.page_number},
         {"image_path", std::move(image_path)},
         {"extracted_text", item.extracted_text},
         {"text_status", kc::domain::to_string(item.text_status)}});
  }
  const nlohmann::json proposal = review.proposal;
  return {{"ok", true},
          {"command", "proposal show"},
          {"result",
           {{"summary", proposal_summary_json(review.summary)},
            {"proposal", proposal},
            {"preview", kc::vault::preview_json(review.preview)},
            {"update_changes", review.update_changes.value_or(nlohmann::json(nullptr))},
            {"citation_evidence", std::move(evidence)}}}};
}

/// Display the complete rendering and unified diff, including compiler-owned
/// metadata/footnotes and preserved user boundaries, before any approval.
void print_preview(const kc::vault::ArticlePreview& preview, const std::filesystem::path& project) {
  std::cout << "\nDestination: " << kc::domain::path_to_utf8(preview.destination)
            << "\nUntracked collision: " << (preview.untracked_collision ? "yes" : "no") << '\n';
  for (const auto& issue : preview.issues) std::cout << "Validation: " << issue.message << '\n';
  if (preview.after) std::cout << "\nExact proposed Markdown\n" << *preview.after;
  std::cout << "\nRendered diff\n" << (!preview.after ? "(diff unavailable: rendering failed validation)\n"
                : preview.diff.empty() ? "(no content changes)\n" : preview.diff);
  if (preview.valid) std::cout << "\nApprove exact preview: " << project_command(project) << " proposal approve " << preview.proposal_id.value
      << " --preview " << preview.token << (preview.allow_overwrite_user_file ? " --allow-overwrite-user-file" : "") << '\n';
  if (preview.matches_approval && !*preview.matches_approval) std::cout << "Approval is stale; revoke, preview, and approve again.\n";
}

/// Build the machine-readable result for a rejection review decision.
nlohmann::json rejection_success_json(
    const kc::domain::ProposalId& proposal_id,
    const std::optional<std::string>& reason) {
  nlohmann::json serialized_reason = nullptr;
  if (reason) {
    serialized_reason = *reason;
  }
  return {{"ok", true},
          {"command", "proposal reject"},
          {"result",
           {{"proposal_id", proposal_id.value},
            {"status", "rejected"},
            {"reason", std::move(serialized_reason)}}}};
}

/// Build the machine-readable result for a committed pending proposal.
nlohmann::json compile_success_json(
    const kc::compiler::CompileResult& result) {
  nlohmann::json article_id = nullptr;
  if (result.article_id) {
    article_id = result.article_id->value;
  }
  return {
      {"ok", true},
      {"command", "compile"},
      {"result",
       {{"proposal_id", result.proposal_id.value},
        {"model_run_id", result.model_run_id.value},
        {"operation", kc::domain::to_string(result.operation)},
        {"article_id", std::move(article_id)},
        {"selected_page_count", result.selected_page_count},
        {"status", "pending"}}}};
}

/// Build the machine-readable result for the review-only approval transition.
nlohmann::json approval_success_json(
    const kc::domain::ProposalId& proposal_id) {
  return {{"ok", true},
          {"command", "proposal approve"},
          {"result",
           {{"proposal_id", proposal_id.value}, {"status", "approved"}}}};
}

/// Build the machine-readable result for one durable vault application.
nlohmann::json apply_success_json(const kc::vault::ApplyResult& result) {
  nlohmann::json backup_path = nullptr;
  if (result.backup_path) {
    backup_path = result.backup_path->generic_string();
  }
  return {
      {"ok", true},
      {"command", "apply"},
      {"result",
       {{"apply_run_id", result.apply_run_id.value},
        {"proposal_id", result.proposal_id.value},
        {"article_id", result.article_id.value},
        {"vault_path", kc::domain::path_to_utf8(result.vault_path)},
        {"backup_path", std::move(backup_path)},
        {"content_sha256", result.content_sha256},
        {"status", "applied"}}}};
}

/// Build the machine-readable local full-text search result.
nlohmann::json search_success_json(
    const std::vector<kc::search::SearchResult>& results) {
  auto matches = nlohmann::json::array();
  for (const auto& result : results) {
    matches.push_back({{"article_id", result.article_id.value},
                       {"title", result.title},
                       {"vault_path", kc::domain::path_to_utf8(result.vault_path)},
                       {"excerpt", result.excerpt},
                       {"relevance", result.relevance}});
  }
  return {{"ok", true},
          {"command", "search"},
          {"result", {{"articles", std::move(matches)}}}};
}

/// Map compiler failures to the stable process exits in CLI_CONTRACT.md.
int compiler_exit_code(const kc::compiler::CompilerErrorKind kind) {
  switch (kind) {
    case kc::compiler::CompilerErrorKind::invalid_project:
    case kc::compiler::CompilerErrorKind::invalid_concept:
      return 2;
    case kc::compiler::CompilerErrorKind::source_not_found:
    case kc::compiler::CompilerErrorKind::no_evidence:
    case kc::compiler::CompilerErrorKind::invalid_state:
      return 3;
    case kc::compiler::CompilerErrorKind::model_failed:
      return 4;
    case kc::compiler::CompilerErrorKind::validation_failed:
      return 5;
    case kc::compiler::CompilerErrorKind::state_error:
      return 6;
  }
  return 6;
}

/// Map compiler failures to the machine-readable CLI error vocabulary.
std::string_view compiler_error_code(
    const kc::compiler::CompilerErrorKind kind) {
  switch (kind) {
    case kc::compiler::CompilerErrorKind::invalid_project:
      return "invalid_project";
    case kc::compiler::CompilerErrorKind::invalid_concept:
      return "invalid_concept";
    case kc::compiler::CompilerErrorKind::source_not_found:
      return "source_not_found";
    case kc::compiler::CompilerErrorKind::no_evidence:
      return "no_evidence";
    case kc::compiler::CompilerErrorKind::model_failed:
      return "model_failed";
    case kc::compiler::CompilerErrorKind::validation_failed:
      return "validation_failed";
    case kc::compiler::CompilerErrorKind::invalid_state:
      return "invalid_state";
    case kc::compiler::CompilerErrorKind::state_error:
      return "state_error";
  }
  return "state_error";
}

/// Map writer failures to the stable process exits in CLI_CONTRACT.md.
int vault_exit_code(const kc::vault::VaultErrorKind kind) {
  switch (kind) {
    case kc::vault::VaultErrorKind::invalid_project:
      return 2;
    case kc::vault::VaultErrorKind::proposal_not_found:
    case kc::vault::VaultErrorKind::invalid_proposal_state:
    case kc::vault::VaultErrorKind::unsafe_write:
      return 3;
    case kc::vault::VaultErrorKind::validation_failed:
      return 5;
    case kc::vault::VaultErrorKind::state_error:
      return 6;
  }
  return 6;
}

/// Map writer failures to a small, script-friendly error vocabulary.
std::string_view vault_error_code(const kc::vault::VaultErrorKind kind) {
  switch (kind) {
    case kc::vault::VaultErrorKind::invalid_project:
      return "invalid_project";
    case kc::vault::VaultErrorKind::proposal_not_found:
      return "proposal_not_found";
    case kc::vault::VaultErrorKind::invalid_proposal_state:
      return "invalid_proposal_state";
    case kc::vault::VaultErrorKind::validation_failed:
      return "validation_failed";
    case kc::vault::VaultErrorKind::unsafe_write:
      return "unsafe_write";
    case kc::vault::VaultErrorKind::state_error:
      return "state_error";
  }
  return "state_error";
}

/// A bad file argument of a bulk command (exit 2, code `invalid_input`).
class InputError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

/// Refuse to start slow work whose output file could not be created later.
void require_new_file(const std::filesystem::path& path) {
  if (std::filesystem::exists(path)) {
    throw InputError("file already exists; choose a new path: " + path.string());
  }
}

/// Create a new file with exactly `text`; never replace one, which may hold
/// the user's edits.
void write_new_file(const std::filesystem::path& path, const std::string_view text) {
#if defined(_WIN32)
  std::FILE* output = _wfopen(path.c_str(), L"wbx");
#else
  std::FILE* output = std::fopen(path.c_str(), "wbx");  // "x": fail if it exists.
#endif
  if (output == nullptr) {
    throw InputError(std::filesystem::exists(path)
                         ? "file already exists; choose a new path: " + path.string()
                         : "could not create file: " + path.string());
  }
  const auto written = std::fwrite(text.data(), 1, text.size(), output);
  if (std::fclose(output) != 0 || written != text.size()) {
    throw InputError("could not write complete file: " + path.string());
  }
}

nlohmann::json read_json_file(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) throw InputError("could not read file: " + path.string());
  try {
    return nlohmann::json::parse(input);
  } catch (const nlohmann::json::exception&) {
    throw InputError("file is not valid JSON: " + path.string());
  }
}

std::string page_list(const std::vector<std::uint32_t>& pages) {
  std::string text;
  for (const auto page : pages) {
    if (!text.empty()) text += ", ";
    text += std::to_string(page);
  }
  return text;
}

/// Exit code for an incomplete discovery: 4 if the model failed, 5 if it only
/// returned replies that failed validation.
int discovery_exit_code(const kc::compiler::ConceptDiscoveryResult& result) {
  if (result.complete()) return 0;
  const auto failed = std::ranges::any_of(result.windows, [](const auto& window) {
    return window.status == kc::domain::ModelRunStatus::failed;
  });
  return failed ? 4 : 5;
}

/// Print what discovery found, in the order bulk compile will use.
void print_discovery(const kc::compiler::ConceptDiscoveryResult& result) {
  std::cout << result.concepts.size() << " concept(s) from " << result.eligible_page_count
            << " reviewed page(s) of " << result.source_id.value << ":\n";
  for (const auto& entry : result.concepts) {
    std::cout << "  " << kc::compiler::to_string(entry.action) << "  " << entry.title
              << "  (pages " << page_list(entry.pages) << ")";
    if (entry.open_proposal_id) std::cout << "  " << entry.open_proposal_id->value;
    std::cout << '\n';
  }
  if (!result.skipped.empty()) {
    std::cout << "Skipped " << result.skipped.size() << ":\n";
    for (const auto& entry : result.skipped) {
      std::cout << "  " << entry.title << ": " << entry.reason << '\n';
    }
  }
  if (!result.pending_review_pages.empty()) {
    std::cout << "Not read yet, because they still need review: pages "
              << page_list(result.pending_review_pages) << '\n';
  }
}

nlohmann::json bulk_compile_items_json(const std::vector<kc::compiler::BulkCompileItem>& items) {
  auto list = nlohmann::json::array();
  for (const auto& item : items) {
    nlohmann::json entry{{"title", item.title}, {"outcome", kc::compiler::to_string(item.outcome)}};
    entry["proposal_id"] = item.result ? nlohmann::json(item.result->proposal_id.value)
                           : item.open_proposal_id ? nlohmann::json(item.open_proposal_id->value)
                                                   : nlohmann::json(nullptr);
    entry["operation"] = item.result ? nlohmann::json(kc::domain::to_string(item.result->operation))
                                     : nlohmann::json(nullptr);
    entry["selected_page_count"] =
        item.result ? nlohmann::json(item.result->selected_page_count) : nlohmann::json(nullptr);
    entry["error"] = item.error_kind
        ? nlohmann::json{{"code", compiler_error_code(*item.error_kind)}, {"message", item.error}}
        : nlohmann::json(nullptr);
    list.push_back(std::move(entry));
  }
  return list;
}

/// Highest per-concept exit code; concepts skipped after model failures count
/// as model failures.
int bulk_compile_exit_code(const std::vector<kc::compiler::BulkCompileItem>& items) {
  int code = 0;
  for (const auto& item : items) {
    if (item.outcome == kc::compiler::BulkCompileOutcome::failed && item.error_kind) {
      code = std::max(code, compiler_exit_code(*item.error_kind));
    } else if (item.outcome == kc::compiler::BulkCompileOutcome::not_attempted) {
      code = std::max(code, 4);
    }
  }
  return code;
}

/// Count added and removed lines of a unified diff, without its headers.
std::pair<std::size_t, std::size_t> diff_line_counts(const std::string& diff) {
  std::size_t added = 0;
  std::size_t removed = 0;
  std::size_t start = 0;
  while (start < diff.size()) {
    auto end = diff.find('\n', start);
    if (end == std::string::npos) end = diff.size();
    const std::string_view line(diff.data() + start, end - start);
    if (line.starts_with('+') && !line.starts_with("+++")) ++added;
    if (line.starts_with('-') && !line.starts_with("---")) ++removed;
    start = end + 1;
  }
  return {added, removed};
}

/// One line per proposal: what it is, where it goes, and how much changes.
std::string batch_summary_line(const kc::vault::ArticlePreview& preview) {
  const auto [added, removed] = diff_line_counts(preview.diff);
  return preview.proposal_id.value + "  " + (preview.before ? "update" : "create") +
         "  " + kc::domain::path_to_utf8(preview.destination) + "  +" + std::to_string(added) +
         " -" + std::to_string(removed);
}

/// A Markdown code fence longer than any backtick run in `text`.
std::string code_fence(const std::string_view text) {
  std::size_t longest = 0;
  std::size_t run = 0;
  for (const auto character : text) {
    run = character == '`' ? run + 1 : 0;
    longest = std::max(longest, run);
  }
  return std::string(std::max<std::size_t>(3, longest + 1), '`');
}

/// The combined review document for `proposal preview --all-pending
/// --review-file`: every proposal's diff and exact Markdown in one place.
std::string batch_review_markdown(const kc::vault::BatchPreview& batch,
                                  const std::string& approve_command) {
  std::string document = "# Pending proposals\n\n";
  document += std::to_string(batch.proposals.size()) + " proposal(s) in this batch, " +
              std::to_string(batch.excluded.size()) + " excluded. Nothing has been approved.\n\n";
  for (std::size_t index = 0; index < batch.proposals.size(); ++index) {
    const auto& preview = batch.proposals[index];
    document += "## " + std::to_string(index + 1) + ". " +
                kc::domain::path_to_utf8(preview.destination.stem()) + "\n\n";
    document += "`" + batch_summary_line(preview) + "`\n\n";
    const auto diff_fence = code_fence(preview.diff);
    document += "### Diff\n\n" + diff_fence + "diff\n" + preview.diff +
                (preview.diff.ends_with('\n') ? "" : "\n") + diff_fence + "\n\n";
    // A new article's diff already holds every line, so show the complete
    // result only where the diff leaves context out.
    if (preview.after && preview.before) {
      const auto fence = code_fence(*preview.after);
      document += "### Exact Markdown\n\n" + fence + "markdown\n" + *preview.after +
                  (preview.after->ends_with('\n') ? "" : "\n") + fence + "\n\n";
    }
  }
  if (!batch.excluded.empty()) {
    document += "## Excluded\n\nThese pending proposals are not in the batch:\n\n";
    for (const auto& preview : batch.excluded) {
      document += "- `" + preview.proposal_id.value + "`: " + preview.issues.front().message + "\n";
    }
    document += "\n";
  }
  if (!batch.proposals.empty()) {
    document += "## Approve this batch\n\n```sh\n" + approve_command + "\n```\n";
  }
  return document;
}

nlohmann::json batch_apply_json(const std::vector<kc::vault::BatchApplyItem>& items) {
  auto list = nlohmann::json::array();
  for (const auto& item : items) {
    nlohmann::json entry{{"proposal_id", item.proposal_id.value},
                         {"outcome", kc::vault::to_string(item.outcome)},
                         {"apply_run_id", nullptr},
                         {"vault_path", nullptr},
                         {"error", nullptr}};
    if (item.result) {
      entry["apply_run_id"] = item.result->apply_run_id.value;
      entry["vault_path"] = kc::domain::path_to_utf8(item.result->vault_path);
    }
    if (!item.error.empty()) {
      entry["error"] = {{"code", item.error_kind ? nlohmann::json(vault_error_code(*item.error_kind))
                                                 : nlohmann::json(nullptr)},
                        {"message", item.error}};
    }
    list.push_back(std::move(entry));
  }
  return list;
}

/// Map review failures to the stable process exits in CLI_CONTRACT.md.
int review_exit_code(const kc::review::ReviewErrorKind kind) {
  switch (kind) {
    case kc::review::ReviewErrorKind::invalid_project:
    case kc::review::ReviewErrorKind::invalid_input:
      return 2;
    case kc::review::ReviewErrorKind::source_not_found:
    case kc::review::ReviewErrorKind::page_not_found:
    case kc::review::ReviewErrorKind::proposal_not_found:
    case kc::review::ReviewErrorKind::invalid_state:
      return 3;
    case kc::review::ReviewErrorKind::state_error:
      return 6;
  }
  return 6;
}

/// Map review failures to a small, script-friendly error vocabulary.
std::string_view review_error_code(const kc::review::ReviewErrorKind kind) {
  switch (kind) {
    case kc::review::ReviewErrorKind::invalid_project:
      return "invalid_project";
    case kc::review::ReviewErrorKind::source_not_found:
      return "source_not_found";
    case kc::review::ReviewErrorKind::page_not_found:
      return "page_not_found";
    case kc::review::ReviewErrorKind::proposal_not_found:
      return "proposal_not_found";
    case kc::review::ReviewErrorKind::invalid_state:
      return "invalid_state";
    case kc::review::ReviewErrorKind::invalid_input:
      return "invalid_input";
    case kc::review::ReviewErrorKind::state_error:
      return "state_error";
  }
  return "state_error";
}

/// Map search failures to the stable process exits in CLI_CONTRACT.md.
int search_exit_code(const kc::search::SearchErrorKind kind) {
  switch (kind) {
    case kc::search::SearchErrorKind::invalid_project:
    case kc::search::SearchErrorKind::invalid_query:
      return 2;
    case kc::search::SearchErrorKind::state_error:
      return 6;
  }
  return 6;
}

/// Map search failures to the machine-readable CLI error vocabulary.
std::string_view search_error_code(const kc::search::SearchErrorKind kind) {
  switch (kind) {
    case kc::search::SearchErrorKind::invalid_project:
      return "invalid_project";
    case kc::search::SearchErrorKind::invalid_query:
      return "invalid_query";
    case kc::search::SearchErrorKind::state_error:
      return "state_error";
  }
  return "state_error";
}

/// Parse the optional proposal-list status without accepting near matches.
kc::domain::ProposalStatus parse_proposal_status(const std::string_view value) {
  if (value == "pending") {
    return kc::domain::ProposalStatus::pending;
  }
  if (value == "approved") {
    return kc::domain::ProposalStatus::approved;
  }
  if (value == "rejected") {
    return kc::domain::ProposalStatus::rejected;
  }
  if (value == "applied") {
    return kc::domain::ProposalStatus::applied;
  }
  if (value == "superseded") {
    return kc::domain::ProposalStatus::superseded;
  }
  throw kc::review::ReviewError(
      kc::review::ReviewErrorKind::invalid_input,
      "proposal status must be pending, approved, rejected, applied, or superseded");
}

/// Read a reviewer correction exactly, including line breaks.
std::string read_correction_file(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw kc::review::ReviewError(
        kc::review::ReviewErrorKind::invalid_input,
        "could not read correction text file: " + path.string());
  }
  std::string text{std::istreambuf_iterator<char>(input),
                   std::istreambuf_iterator<char>()};
  if (input.bad()) {
    throw kc::review::ReviewError(
        kc::review::ReviewErrorKind::invalid_input,
        "could not read complete correction text file: " + path.string());
  }
  return text;
}

/// Write an OCR draft for editing exactly as stored. Never replace an existing
/// file: it may hold a reviewer's unsubmitted corrections.
void write_new_draft_file(const std::filesystem::path& path, const std::string_view text) {
#if defined(_WIN32)
  std::FILE* output = _wfopen(path.c_str(), L"wbx");
#else
  std::FILE* output = std::fopen(path.c_str(), "wbx");  // "x": fail if it exists.
#endif
  if (output == nullptr) {
    throw kc::review::ReviewError(
        kc::review::ReviewErrorKind::invalid_input,
        std::filesystem::exists(path)
            ? "draft file already exists; choose a new path so unsubmitted edits are kept: " + path.string()
            : "could not create draft file: " + path.string());
  }
  const auto written = std::fwrite(text.data(), 1, text.size(), output);
  if (std::fclose(output) != 0 || written != text.size()) {
    throw kc::review::ReviewError(kc::review::ReviewErrorKind::invalid_input,
                                  "could not write complete draft file: " + path.string());
  }
}

/// Serialize a read-only correction preview for scripts and a future UI.
nlohmann::json correction_preview_json(const kc::review::PageCorrectionPreview& preview) {
  return {{"page_id", preview.page.page_id.value},
          {"page_number", preview.page.page_number},
          {"text_status", kc::domain::to_string(preview.page.text_status)},
          {"extraction_method", kc::domain::to_string(preview.page.extraction_method)},
          {"draft_text_sha256", preview.draft_text_sha256},
          {"corrected_text_sha256", preview.corrected_text_sha256},
          {"unchanged", preview.unchanged},
          {"diff", preview.diff},
          {"creates_new_page_identity", preview.creates_new_page_identity},
          {"compile_eligible_now", preview.compile_eligible_now},
          {"text_status_after_submit", "reviewed"},
          {"compile_eligible_after_submit", true}};
}

/// List the files written by a batch export and how to submit them.
nlohmann::json batch_export_json(const kc::review::BatchExportResult& exported,
                                 const std::string& submit_command) {
  auto pages = nlohmann::json::array();
  for (const auto& page : exported.pages) {
    pages.push_back({{"page_number", page.page_number},
                     {"text_path", kc::domain::path_to_utf8(page.text_path)},
                     {"image_path", page.image_path
                                        ? nlohmann::json(kc::domain::path_to_utf8(*page.image_path))
                                        : nlohmann::json(nullptr)}});
  }
  const auto empty = pages.empty();
  return {{"ok", true},
          {"command", "review extraction"},
          {"result",
           {{"source_id", exported.source_id.value},
            {"source_version_id", exported.source_version_id.value},
            {"directory", empty ? nlohmann::json(nullptr)
                                : nlohmann::json(kc::domain::path_to_utf8(exported.directory))},
            {"submit_command", empty ? nlohmann::json(nullptr) : nlohmann::json(submit_command)},
            {"pages", std::move(pages)}}}};
}

/// Report every page's outcome, including successes committed beside failures.
nlohmann::json batch_submit_json(const kc::domain::SourceId& source_id,
                                 const std::vector<kc::review::BatchPageResult>& results) {
  auto pages = nlohmann::json::array();
  bool failed = false;
  for (const auto& page : results) {
    nlohmann::json item{{"page_number", page.page_number},
                        {"outcome", kc::review::to_string(page.outcome)}};
    if (page.correction) {
      item["page_id"] = page.correction->page_id.value;
      item["text_sha256"] = page.correction->text_sha256;
    }
    if (page.failure) {
      failed = true;
      item["error"] = {{"code", review_error_code(page.failure->kind)},
                       {"message", page.failure->message}};
    }
    pages.push_back(std::move(item));
  }
  nlohmann::json document{{"ok", !failed},
                          {"command", "review extraction"},
                          {"result", {{"source_id", source_id.value}, {"pages", std::move(pages)}}}};
  if (failed) {
    document["error"] = {{"code", "batch_incomplete"},
                         {"message", "One or more pages were refused; see result.pages. "
                                     "Other submitted pages remain reviewed."}};
  }
  return document;
}

/// Report every page's suggestion, including those saved beside failures.
/// `review_path` is empty when no page has a suggestion to check.
nlohmann::json batch_suggest_json(const kc::domain::SourceId& source_id, const std::string& model,
                                  const std::optional<std::string>& review_path,
                                  const std::vector<kc::review::PageSuggestionResult>& results) {
  auto pages = nlohmann::json::array();
  bool failed = false;
  for (const auto& page : results) {
    nlohmann::json item{{"page_number", page.page_number},
                        {"outcome", kc::review::to_string(page.outcome)}};
    if (page.text_path) {
      item["text_path"] = kc::domain::path_to_utf8(*page.text_path);
      item["flags"] = nlohmann::json::array();
      for (const auto& flag : page.flags) {
        item["flags"].push_back({{"line", flag.line},
                                 {"unmatched", flag.unmatched},
                                 {"swapped", flag.swapped},
                                 {"words", flag.words},
                                 {"missing", flag.missing}});
      }
      item["unchecked"] = {{"page", page.unchecked.page},
                           {"lines", page.unchecked.lines},
                           {"ocr_lines", page.unchecked.draft_lines}};
    }
    if (page.error) item["error"] = *page.error;
    failed = failed || page.outcome == kc::review::SuggestionOutcome::failed ||
             page.outcome == kc::review::SuggestionOutcome::not_attempted;
    pages.push_back(std::move(item));
  }
  nlohmann::json document{
      {"ok", !failed},
      {"command", "review extraction"},
      {"result",
       {{"source_id", source_id.value},
        {"model", model},
        {"review_path", review_path ? nlohmann::json(*review_path) : nlohmann::json(nullptr)},
        {"pages", std::move(pages)}}}};
  if (failed) {
    document["error"] = {{"code", "batch_incomplete"},
                         {"message", "One or more pages have no suggestion; see result.pages. "
                                     "Run the command again to retry them."}};
  }
  return document;
}

/// Discover a project while preserving review-specific error classification.
void discover_review_project_if_unspecified(
    std::filesystem::path& project, const CLI::Option& project_option,
    const std::string_view command) {
  if (project_option.count() != 0U) {
    return;
  }
  const auto discovered = find_project_root(std::filesystem::current_path());
  if (!discovered) {
    throw kc::review::ReviewError(
        kc::review::ReviewErrorKind::invalid_project,
        "no kc.json found in the current directory or its parents; run 'kc "
        "init' first before '" +
            std::string(command) + "'");
  }
  project = *discovered;
}

/// Apply project discovery consistently to all commands that require state.
void discover_project_if_unspecified(
    std::filesystem::path& project, const CLI::Option& project_option,
    const std::string_view command) {
  if (project_option.count() != 0U) {
    return;
  }
  const auto discovered = find_project_root(std::filesystem::current_path());
  if (!discovered) {
    throw kc::vault::VaultError(
        kc::vault::VaultErrorKind::invalid_project,
        "no kc.json found in the current directory or its parents; run 'kc "
        "init' first before '" +
            std::string(command) + "'");
  }
  project = *discovered;
}

/// Machine-readable `kc status`: every count the human report shows.
nlohmann::json status_success_json(const kc::status::ProjectStatus& status) {
  auto sources = nlohmann::json::array();
  for (const auto& source : status.sources) {
    sources.push_back(
        {{"source_id", source.source_id.value},
         {"display_name", source.display_name},
         {"source_kind", kc::domain::to_string(source.source_kind)},
         {"handwritten", source.handwritten},
         {"latest_version_id", source.latest_version_id.value},
         {"original_filename", source.original_filename},
         {"version_count", source.version_count},
         {"extraction_status", source.extraction_status
                                   ? nlohmann::json(*source.extraction_status)
                                   : nlohmann::json(nullptr)},
         {"pages", {{"total", source.page_count},
                    {"ready", source.ready_pages},
                    {"pending_review", source.pending_review_pages},
                    {"failed", source.failed_pages},
                    {"blank", source.blank_pages}}},
         {"review_folder",
          source.review_folder
              ? nlohmann::json{{"directory",
                                kc::domain::path_to_utf8(source.review_folder->directory)},
                               {"pending_pages", source.review_folder->pending_pages},
                               {"pages_without_suggestion",
                                source.review_folder->pages_without_suggestion}}
              : nlohmann::json(nullptr)},
         {"next_command", [&source] {
            const auto next = kc::status::next_command(source);
            return next ? nlohmann::json(*next) : nlohmann::json(nullptr);
          }()}});
  }
  auto open = nlohmann::json::array();
  for (const auto& proposal : status.open_proposals) {
    open.push_back({{"proposal_id", proposal.proposal_id.value},
                    {"status", kc::domain::to_string(proposal.status)},
                    {"operation", kc::domain::to_string(proposal.operation)},
                    {"title", proposal.title},
                    {"created_at", proposal.created_at}});
  }
  auto articles = nlohmann::json::array();
  for (const auto& article : status.articles) {
    articles.push_back({{"article_id", article.article_id.value},
                        {"title", article.title},
                        {"vault_path", kc::domain::path_to_utf8(article.vault_path)},
                        {"updated_at", article.updated_at}});
  }
  const auto& counts = status.proposals;
  return {{"ok", true},
          {"command", "status"},
          {"result",
           {{"project_root", kc::domain::path_to_utf8(status.project_root)},
            {"vault_path", kc::domain::path_to_utf8(status.vault_path)},
            {"sources", std::move(sources)},
            {"proposals", {{"pending", counts.pending},
                           {"approved", counts.approved},
                           {"rejected", counts.rejected},
                           {"applied", counts.applied},
                           {"superseded", counts.superseded},
                           {"open", std::move(open)}}},
            {"articles", std::move(articles)},
            {"recovery", {{"interrupted_operations", status.recovery.interrupted_operations},
                          {"running_extractions", status.recovery.running_extractions}}}}}};
}

/// Human-readable `kc status`: sources first, since their IDs drive every
/// other command, then proposals awaiting a decision, articles, and recovery.
void print_status(const kc::status::ProjectStatus& status) {
  std::cout << "Project " << kc::domain::path_to_utf8(status.project_root) << " (vault "
            << kc::domain::path_to_utf8(status.vault_path) << ")\n";

  std::cout << "\nSources (" << status.sources.size() << ")\n";
  if (status.sources.empty()) std::cout << "  none; add one with: kc import FILE\n";
  for (const auto& source : status.sources) {
    std::cout << "  " << source.source_id.value << "  " << source.display_name << "  ["
              << kc::domain::to_string(source.source_kind)
              << (source.handwritten ? ", handwritten" : "");
    if (source.version_count > 1U) std::cout << ", " << source.version_count << " versions";
    std::cout << "]\n    ";
    if (!source.extraction_status) {
      std::cout << "not extracted";
    } else {
      std::cout << source.page_count << " page(s): " << source.ready_pages << " ready, "
                << source.pending_review_pages << " pending review, " << source.failed_pages
                << " failed";
      if (source.blank_pages != 0U) std::cout << ", " << source.blank_pages << " blank";
      if (*source.extraction_status != "completed") {
        std::cout << " (last extraction " << *source.extraction_status << ")";
      }
    }
    std::cout << '\n';
    if (const auto next = kc::status::next_command(source)) std::cout << "    next: " << *next << '\n';
    if (source.failed_pages != 0U) {
      // Pages that failed before blank pages had their own status may only
      // need a recheck, which keeps every reviewed page.
      std::cout << "    failed pages: recheck them with kc extract " << source.source_id.value
                << " --retry-failed\n";
    }
  }

  const auto& counts = status.proposals;
  std::cout << "\nProposals: " << counts.pending << " pending, " << counts.approved
            << " approved, " << counts.applied << " applied, " << counts.rejected
            << " rejected, " << counts.superseded << " superseded\n";
  for (const auto& proposal : status.open_proposals) {
    const bool approved = proposal.status == kc::domain::ProposalStatus::approved;
    std::cout << "  " << proposal.proposal_id.value << "  "
              << kc::domain::to_string(proposal.status) << "  "
              << (proposal.operation == kc::domain::ProposalOperation::update_article ? "update"
                                                                                       : "create")
              << "  " << (proposal.title.empty() ? "(untitled)" : proposal.title)
              << "\n    next: kc " << (approved ? "apply " : "proposal show ")
              << proposal.proposal_id.value << '\n';
  }
  // Several open proposals are easier to review and apply as one batch.
  if (counts.pending > 1U) {
    std::cout << "  next for all " << counts.pending
              << " pending: kc proposal preview --all-pending --review-file review.md\n";
  }
  if (counts.approved > 1U) {
    std::cout << "  next for all " << counts.approved << " approved: kc apply --all-approved\n";
  }

  std::cout << "\nArticles ("<< status.articles.size() << ")\n";
  for (const auto& article : status.articles) {
    std::cout << "  " << article.title << "  " << kc::domain::path_to_utf8(article.vault_path)
              << '\n';
  }

  if (status.recovery.any()) {
    std::cout << "\nRecovery: " << status.recovery.interrupted_operations
              << " interrupted vault operation(s), " << status.recovery.running_extractions
              << " extraction run(s) marked running\n    next: kc recover\n";
  }
}

/// Machine-readable `kc doctor`. Failed checks keep the full result, like a
/// failed import batch, so a script can see every check at once.
nlohmann::json doctor_json(const kc::status::DoctorReport& report) {
  auto checks = nlohmann::json::array();
  for (const auto& check : report.checks) {
    checks.push_back({{"name", check.name},
                      {"outcome", kc::status::to_string(check.outcome)},
                      {"detail", check.detail},
                      {"hint", check.hint.empty() ? nlohmann::json(nullptr)
                                                  : nlohmann::json(check.hint)}});
  }
  const bool ok = report.exit_code() == 0;
  nlohmann::json document{{"ok", ok}, {"command", "doctor"},
                          {"result", {{"checks", std::move(checks)}}}};
  if (!ok) {
    document["error"] = {{"code", "checks_failed"},
                         {"message", "One or more checks failed; see result.checks."}};
  }
  return document;
}

/// Human-readable `kc doctor`: one aligned line per check, then its fix.
void print_doctor(const kc::status::DoctorReport& report) {
  for (const auto& check : report.checks) {
    const auto outcome = kc::status::to_string(check.outcome);
    std::cout << outcome << std::string(9U - std::min<std::size_t>(outcome.size(), 8U), ' ')
              << check.name << std::string(17U - std::min<std::size_t>(check.name.size(), 16U), ' ')
              << check.detail << '\n';
    if (!check.hint.empty()) std::cout << std::string(26U, ' ') << "fix: " << check.hint << '\n';
  }
}

}  // namespace

int main(const int argc, char** argv) {
  // Define the command-line interface before parsing so CLI11 can generate help
  // and validate required subcommands consistently.
  CLI::App app{"Compile personal learning sources into a source-grounded knowledge base", "kc"};
  app.set_version_flag("--version", "kc " KC_VERSION);
  app.require_subcommand(1);

  std::filesystem::path project = std::filesystem::current_path();
  bool json_output = false;
  bool quiet = false;
  auto* project_option = app.add_option("--project", project, "Project root");
  app.add_flag("--json", json_output, "Emit one JSON document to standard output");
  app.add_flag("--quiet", quiet, "Suppress progress output");

  auto* init = app.add_subcommand("init", "Create a project and initialize its state database");
  init->fallthrough();
  std::filesystem::path vault = "vault";
  init->add_option("--vault", vault, "Project-relative Obsidian vault path");

  auto* doctor_command = app.add_subcommand(
      "doctor", "Check configuration, state, PDF and OCR tools, the local model, and recovery");
  doctor_command->fallthrough();
  auto* status_command = app.add_subcommand(
      "status", "List sources with page review counts, open proposals, and articles");
  status_command->fallthrough();

  auto* import_command =
      app.add_subcommand("import", "Register sources and retain immutable project-local copies");
  import_command->fallthrough();
  std::vector<std::filesystem::path> source_files;
  std::string revision_source_id;
  auto* revision_source_option = import_command->add_option(
      "--source", revision_source_id, "Add one file as a revision of this source ID");
  bool handwritten_source = false;
  import_command->add_flag(
      "--handwritten", handwritten_source,
      "Mark PDFs as handwriting: extract every page with Apple Vision OCR and require review");
  import_command->add_option("FILE", source_files, "Markdown, text, or PDF source file")
      ->required()
      ->expected(-1);

  auto* extract_command =
      app.add_subcommand("extract", "Extract page text and retain PDF page images");
  extract_command->fallthrough();
  std::string extract_source_id;
  bool force_extraction = false;
  kc::extraction::ExtractionReviewOverride review_override;
  kc::extraction::ExtractionOcrOverride ocr_override;
  extract_command->add_option("SOURCE_ID", extract_source_id, "Imported source ID")
      ->required();
  auto* force_option = extract_command->add_flag(
      "--force", force_extraction, "Replace existing extraction state");
  bool retry_failed = false;
  auto* retry_failed_option = extract_command->add_flag(
      "--retry-failed", retry_failed,
      "Recheck only failed pages (blank, or readable by OCR now); reviewed pages are kept");
  retry_failed_option->excludes(force_option);
  auto* all_review_pages = extract_command->add_flag(
      "--require-review", review_override.all_pages,
      "Require manual review of extracted text for the entire PDF");
  extract_command->add_option(
      "--review-page", review_override.page_numbers,
      "Require manual review for this physical PDF page (repeatable)")
      ->type_size(1)
      ->check(CLI::PositiveNumber)
      ->excludes(all_review_pages)
      ->excludes(retry_failed_option);
  auto* all_ocr_pages = extract_command->add_flag(
      "--ocr-all", ocr_override.all_pages,
      "Bypass embedded text and use the configured OCR provider on all PDF pages");
  extract_command->add_option(
      "--ocr-page", ocr_override.page_numbers,
      "Bypass embedded text and use OCR on this physical PDF page (repeatable)")
      ->type_size(1)
      ->check(CLI::PositiveNumber)
      ->excludes(all_ocr_pages)
      ->excludes(retry_failed_option);
  // Overrides change how every page is extracted, so they need --force.
  retry_failed_option->excludes(all_review_pages)->excludes(all_ocr_pages);

  auto* compile_command = app.add_subcommand(
      "compile", "Select evidence and create a validated pending proposal");
  compile_command->fallthrough();
  std::string concept_title;
  std::vector<std::string> compile_source_ids;
  bool regenerate_concept = false;
  compile_command->add_flag("--regenerate", regenerate_concept,
      "Explicitly replace approved content; proposal show lists removals (default: additive)");
  auto* concept_option = compile_command->add_option("--concept", concept_title, "Concept title");
  auto* compile_source_option = compile_command
      ->add_option("--source", compile_source_ids,
                   "Restrict evidence to one or more imported source IDs")
      ->expected(-1);
  // Bulk modes: one pending proposal per concept, each from its own pages.
  std::string compile_all_from;
  std::filesystem::path compile_concepts_file;
  auto* all_from_option = compile_command->add_option(
      "--all-from", compile_all_from,
      "Discover the concepts in a source and compile every one");
  auto* concepts_file_option = compile_command->add_option(
      "--concepts-file", compile_concepts_file,
      "Compile every concept in a list written by 'kc concepts --out'");
  for (auto* bulk : {all_from_option, concepts_file_option}) {
    bulk->excludes(concept_option)->excludes(compile_source_option)->excludes("--regenerate");
  }
  all_from_option->excludes(concepts_file_option);

  auto* concepts_command = app.add_subcommand(
      "concepts", "List the concepts a source's reviewed pages cover, without compiling");
  concepts_command->fallthrough();
  std::string concepts_source_id;
  std::filesystem::path concepts_output_file;
  concepts_command->add_option("SOURCE_ID", concepts_source_id, "Imported source ID")->required();
  concepts_command->add_option("--out", concepts_output_file,
      "Write the concept list to a new file you can edit and pass to 'compile --concepts-file'");

  auto* review_command =
      app.add_subcommand("review", "Inspect and correct extracted source evidence");
  review_command->fallthrough();
  review_command->require_subcommand(1);
  auto* review_extraction_command = review_command->add_subcommand(
      "extraction", "Show page image, extracted text, and status together");
  review_extraction_command->fallthrough();
  std::string review_source_id;
  std::uint32_t review_page_number = 0;
  std::string correction_text;
  std::filesystem::path correction_text_file;
  bool accept_extraction_text = false;
  bool open_extraction_image = false;
  review_extraction_command
      ->add_option("SOURCE_ID", review_source_id, "Imported source ID")
      ->required();
  auto* review_page_option = review_extraction_command->add_option(
      "--page", review_page_number,
      "Show one page, and identify the page when correcting text");
  auto* correction_text_option = review_extraction_command->add_option(
      "--text", correction_text, "Replace the selected page's extracted text");
  auto* correction_file_option = review_extraction_command->add_option(
      "--text-file", correction_text_file,
      "Read replacement text exactly from a UTF-8 file");
  correction_text_option->needs(review_page_option)->excludes(correction_file_option);
  correction_file_option->needs(review_page_option)->excludes(correction_text_option);

  auto* accept_option = review_extraction_command->add_flag("--accept", accept_extraction_text,
      "Record reviewed text unchanged")->needs(review_page_option)->excludes(correction_text_option)->excludes(correction_file_option);
  review_extraction_command->add_flag("--open-image", open_extraction_image,
      "Open the selected page in the default image viewer")->needs(review_page_option);
  // Correction loop: export the draft, edit it beside the image, preview the
  // diff, then submit bound to the exported draft's hash.
  std::filesystem::path draft_output_file;
  bool preview_correction = false;
  std::string expected_draft_sha256;
  auto* draft_output_option = review_extraction_command->add_option(
      "--draft-out", draft_output_file,
      "Write the selected page's current text exactly to a new file for editing");
  draft_output_option->needs(review_page_option)
      ->excludes(correction_text_option)->excludes(correction_file_option)->excludes(accept_option);
  auto* preview_correction_option = review_extraction_command->add_flag(
      "--preview", preview_correction,
      "With --text or --text-file, show the diff against the current draft without submitting");
  preview_correction_option->needs(review_page_option)->excludes(accept_option)->excludes(draft_output_option);
  auto* expected_draft_option = review_extraction_command->add_option(
      "--expect-text-sha256", expected_draft_sha256,
      "Refuse to preview, correct, or accept if the draft's text SHA-256 differs");
  expected_draft_option->needs(review_page_option)->excludes(draft_output_option);
  // Batch loop: export every pending page to one folder, edit, submit them all.
  // Single-page options all need --page, so excluding it separates the modes.
  std::filesystem::path batch_export_directory;
  std::filesystem::path batch_submit_directory;
  bool accept_unchanged_drafts = false;
  auto* batch_export_option = review_extraction_command->add_option(
      "--export-dir", batch_export_directory,
      "Write every page needing review (text and image) to a new or empty folder");
  batch_export_option->excludes(review_page_option);
  auto* batch_submit_option = review_extraction_command->add_option(
      "--submit-dir", batch_submit_directory,
      "Submit the edited page files of an exported folder");
  batch_submit_option->excludes(review_page_option)->excludes(batch_export_option);
  review_extraction_command->add_flag(
      "--accept-unchanged", accept_unchanged_drafts,
      "With --submit-dir, also accept drafts you did not edit")->needs(batch_submit_option);
  std::vector<std::uint32_t> accepted_suggestions;
  review_extraction_command->add_option(
      "--accept-suggestions", accepted_suggestions,
      "With --submit-dir, accept the suggestions you checked on these pages (such as 14,16)")
      ->delimiter(',')->allow_extra_args(false)->needs(batch_submit_option);
  std::filesystem::path batch_suggest_directory;
  // Empty means "use providers.llm.ollama.vision_model from kc.json".
  std::string suggestion_model;
  auto* batch_suggest_option = review_extraction_command->add_option(
      "--suggest-dir", batch_suggest_directory,
      "Write a local vision model's transcription beside each draft of an exported folder");
  batch_suggest_option->excludes(review_page_option)->excludes(batch_export_option)
      ->excludes(batch_submit_option);
  review_extraction_command->add_option(
      "--suggest-model", suggestion_model,
      "Ollama vision model for --suggest-dir (default: providers.llm.ollama.vision_model "
      "in kc.json, or " + std::string(kc::models::default_page_transcription_model) + ")")
      ->needs(batch_suggest_option);

  auto* proposal_command =
      app.add_subcommand("proposal", "Review immutable article proposals");
  proposal_command->fallthrough();
  proposal_command->require_subcommand(1);
  auto* proposal_list_command = proposal_command->add_subcommand(
      "list", "List proposals and their review states");
  proposal_list_command->fallthrough();
  std::string proposal_list_status;
  proposal_list_command->add_option(
      "--status", proposal_list_status,
      "Restrict results to pending, approved, rejected, applied, or superseded");

  auto* proposal_show_command = proposal_command->add_subcommand(
      "show", "Inspect proposal sections, citations, and source pages");
  proposal_show_command->fallthrough();
  std::string show_proposal_id;
  proposal_show_command
      ->add_option("PROPOSAL_ID", show_proposal_id, "Proposal ID")
      ->required();

  bool preview_overwrite = false;
  proposal_show_command->add_flag("--allow-overwrite-user-file", preview_overwrite,
      "Preview complete replacement of an untracked collision");
  auto* proposal_preview_command = proposal_command->add_subcommand("preview", "Inspect exact Markdown/diff and all rendering validation issues");
  proposal_preview_command->fallthrough();
  std::string preview_proposal_id;
  auto* preview_id_option = proposal_preview_command->add_option("PROPOSAL_ID", preview_proposal_id);
  auto* preview_overwrite_option =
      proposal_preview_command->add_flag("--allow-overwrite-user-file", preview_overwrite);
  bool preview_all_pending = false;
  std::filesystem::path batch_review_file;
  auto* preview_all_option = proposal_preview_command->add_flag(
      "--all-pending", preview_all_pending,
      "Preview every pending proposal together and print one batch approval token");
  preview_all_option->excludes(preview_id_option)->excludes(preview_overwrite_option);
  proposal_preview_command->add_option("--review-file", batch_review_file,
      "With --all-pending, write every article and diff to one new Markdown file")
      ->needs(preview_all_option);
  auto* revoke_command = proposal_command->add_subcommand("revoke", "Revoke an unused approval without writing the vault");
  revoke_command->fallthrough();
  std::string revoke_proposal_id;
  revoke_command->add_option("PROPOSAL_ID", revoke_proposal_id)->required();

  auto* approve_command = proposal_command->add_subcommand(
      "approve", "Approve a pending proposal without writing the vault");
  approve_command->fallthrough();
  std::string approve_proposal_id;
  auto* approve_id_option = approve_command->add_option(
      "PROPOSAL_ID", approve_proposal_id, "Pending proposal ID");

  std::string approval_preview_token;
  bool approval_overwrite = false;
  bool approve_all_pending = false;
  approve_command->add_option("--preview", approval_preview_token, "Exact SHA-256 token printed by proposal show/preview");
  auto* approve_overwrite_option = approve_command->add_flag(
      "--allow-overwrite-user-file", approval_overwrite,
      "Approve the explicitly previewed replacement of an untracked file");
  approve_command->add_flag("--all-pending", approve_all_pending,
      "Approve the batch shown by 'proposal preview --all-pending'; --preview is its batch token")
      ->excludes(approve_id_option)->excludes(approve_overwrite_option);

  auto* reject_command = proposal_command->add_subcommand(
      "reject", "Reject a pending proposal without writing the vault");
  reject_command->fallthrough();
  std::string reject_proposal_id;
  std::string rejection_reason;
  reject_command
      ->add_option("PROPOSAL_ID", reject_proposal_id, "Pending proposal ID")
      ->required();
  reject_command->add_option("--reason", rejection_reason,
                             "Optional human review reason");

  auto* apply_command = app.add_subcommand(
      "apply", "Atomically apply an approved proposal to the vault");
  apply_command->fallthrough();
  std::string apply_proposal_id;
  bool allow_overwrite_user_file = false;
  auto* apply_id_option =
      apply_command->add_option("PROPOSAL_ID", apply_proposal_id, "Approved proposal ID");
  auto* apply_overwrite_option = apply_command->add_flag(
      "--allow-overwrite-user-file", allow_overwrite_user_file,
      "Explicitly permit replacing an untracked colliding Markdown file");
  bool apply_all_approved = false;
  apply_command->add_flag("--all-approved", apply_all_approved,
      "Apply every approved proposal, one atomic article at a time")
      ->excludes(apply_id_option)->excludes(apply_overwrite_option);

  auto* history_command = app.add_subcommand("history", "Inspect applied revisions and restore audit history");
  history_command->fallthrough();
  std::string history_article;
  history_command->add_option("ARTICLE_ID",history_article,"Optional article ID");
  auto* restore_command = app.add_subcommand("restore", "Preview or restore an exact historical article revision");
  restore_command->fallthrough();
  std::string restore_run_id;
  std::string restore_token;
  restore_command->add_option("APPLY_RUN_ID",restore_run_id)->required();
  restore_command->add_option("--preview",restore_token,"Execute only this exact reviewed restore token");
  auto* recover_command = app.add_subcommand("recover", "Recover interrupted operations or keep conflicting user edits");
  recover_command->fallthrough();
  bool keep_user_file = false;
  recover_command->add_flag("--keep-user-file",keep_user_file,"Archive interrupted journal, preserve current user bytes and retain recovery artifacts");

  auto* vault_command = app.add_subcommand("vault", "Check the vault or rebuild its search index");
  vault_command->fallthrough();
  vault_command->require_subcommand(1);
  auto* vault_check_command = vault_command->add_subcommand(
      "check", "Report missing, moved, or edited articles, broken source links, and source disk use");
  vault_check_command->fallthrough();
  auto* vault_reindex_command = vault_command->add_subcommand(
      "reindex", "Rebuild search from the current article files and record moved articles");
  vault_reindex_command->fallthrough();

  auto* search_command = app.add_subcommand(
      "search", "Search generated article titles, aliases, and body text");
  search_command->fallthrough();
  std::string search_query;
  std::size_t search_limit = 20U;
  search_command->add_option("QUERY", search_query, "Keyword search query")
      ->required();
  search_command
      ->add_option("--limit", search_limit,
                   "Maximum results to return (1-100)")
      ->check(CLI::Range(1U, 100U));

  // Parsing the CLI inputs
  try {
    app.parse(argc, argv);
  } catch (const CLI::ParseError& error) {
    // CLI11 reports --help and --version as "errors" with exit code 0: print
    // them and succeed. Every real parse error maps to the contract's exit 2.
    return app.exit(error) == 0 ? 0 : 2;
  }

  // Each command takes either one ID or its bulk mode. CLI11 cannot require
  // "exactly one of a positional and a flag", so check that here.
  const auto missing_mode = [&](const std::string_view command, const std::string_view message) {
    if (json_output) {
      std::cout << error_json(command, "invalid_arguments", message).dump() << '\n';
    } else {
      std::cerr << "kc " << command << ": " << message << '\n';
    }
    return 2;
  };
  if (*compile_command && concept_option->count() == 0U && all_from_option->count() == 0U &&
      concepts_file_option->count() == 0U) {
    return missing_mode("compile", "pass --concept TITLE, --all-from SOURCE_ID, or --concepts-file FILE");
  }
  if (*proposal_preview_command && preview_id_option->count() == 0U && !preview_all_pending) {
    return missing_mode("proposal preview", "pass PROPOSAL_ID or --all-pending");
  }
  if (*approve_command && approve_id_option->count() == 0U && !approve_all_pending) {
    return missing_mode("proposal approve", "pass PROPOSAL_ID or --all-pending");
  }
  if (*apply_command && apply_id_option->count() == 0U && !apply_all_approved) {
    return missing_mode("apply", "pass PROPOSAL_ID or --all-approved");
  }

  if (*init) {
    try {
      // Initialization is deliberately offline: it only creates local files
      // and applies SQLite migrations.
      const auto result = kc::storage::initialize_project(
          {.project_root = project,
           .vault_path = vault,
           .migration_directory = migration_directory(argv[0])});
      if (json_output) {
        std::cout << success_json(result).dump() << '\n';
      } else if (!quiet) {
        std::cout << (result.created ? "Initialized" : "Validated") << " knowledge compiler project at "
                  << std::filesystem::absolute(project).lexically_normal().string() << '\n';
        if (!result.applied_migrations.empty()) {
          std::cout << "Applied " << result.applied_migrations.size() << " migration(s).\n";
        }
      }
      return 0; // completed successfully
    }

    catch (const kc::storage::StorageError& error) {
      if (json_output) {
        std::cout << error_json("init", "invalid_project", error.what()).dump() << '\n';
      } else {
        std::cerr << "kc init: " << error.what() << '\n';
      }
      return 2; // invalid command arguments or invalid project config
    }

    catch (const std::exception& error) {
      if (json_output) {
        std::cout << error_json("init", "internal_error", error.what()).dump() << '\n';
      } else {
        std::cerr << "kc init: unexpected error: " << error.what() << '\n';
      }
      return 6; // unexpected internal error
    }
  }

  if (*doctor_command) {
    try {
      // Doctor runs even outside a project, so missing tools can be found
      // before 'kc init'; the config check then reports the missing kc.json.
      if (project_option->count() == 0U) {
        project = find_project_root(std::filesystem::current_path())
                      .value_or(std::filesystem::current_path());
      }
      const auto report = kc::status::run_doctor(
          {.project_root = project, .migration_directory = migration_directory(argv[0])});
      if (json_output) {
        std::cout << doctor_json(report).dump() << '\n';
      } else if (!quiet || report.exit_code() != 0) {
        print_doctor(report);
      }
      return report.exit_code();
    } catch (const std::exception& error) {
      if (json_output) {
        std::cout << error_json("doctor", "internal_error", error.what()).dump() << '\n';
      } else {
        std::cerr << "kc doctor: unexpected error: " << error.what() << '\n';
      }
      return 6;
    }
  }

  if (*status_command) {
    try {
      if (project_option->count() == 0U) {
        const auto discovered = find_project_root(std::filesystem::current_path());
        if (!discovered) {
          throw kc::status::StatusError(
              kc::status::StatusErrorKind::invalid_project,
              "no kc.json found in the current directory or its parents; run 'kc init' first");
        }
        project = *discovered;
      }
      const auto status = kc::status::read_project_status(project);
      if (json_output) {
        std::cout << status_success_json(status).dump() << '\n';
      } else if (!quiet) {
        print_status(status);
      }
      return 0;
    } catch (const kc::status::StatusError& error) {
      const bool invalid = error.kind() == kc::status::StatusErrorKind::invalid_project;
      if (json_output) {
        std::cout << error_json("status", invalid ? "invalid_project" : "state_error",
                                error.what())
                         .dump()
                  << '\n';
      } else {
        std::cerr << "kc status: " << error.what() << '\n';
      }
      return invalid ? 2 : 6;
    } catch (const std::exception& error) {
      if (json_output) {
        std::cout << error_json("status", "internal_error", error.what()).dump() << '\n';
      } else {
        std::cerr << "kc status: unexpected error: " << error.what() << '\n';
      }
      return 6;
    }
  }

  if (*import_command) {
    try {
      if (project_option->count() == 0U) {
        const auto discovered = find_project_root(std::filesystem::current_path());
        if (!discovered) {
          throw kc::source_import::ImportError(
              kc::source_import::ImportErrorKind::invalid_project,
              "no kc.json found in the current directory or its parents; run 'kc init' first");
        }
        project = *discovered;
      }

      if (revision_source_option->count() != 0U && source_files.size() != 1U) {
        throw kc::source_import::ImportError(
            kc::source_import::ImportErrorKind::invalid_input,
            "--source requires exactly one revision file");
      }
      kc::source_import::SourceImporter importer(project);
      std::vector<kc::source_import::ImportFileResult> results;
      if (revision_source_option->count() == 0U) {
        results = importer.import_files(source_files, handwritten_source);
      } else {
        results.push_back(
            {source_files.front(),
             importer.import_file(source_files.front(),
                                  {.source_id = kc::domain::SourceId{revision_source_id},
                                   .handwritten = handwritten_source}),
             std::nullopt});
      }
      int exit_code = 0;
      for (const auto& file : results) {
        if (file.failure) {
          exit_code = std::max(exit_code, import_exit_code(file.failure->kind));
        }
      }
      if (json_output) {
        std::cout << import_results_json(results).dump() << '\n';
      } else {
        for (const auto& file : results) {
          if (file.failure) {
            std::cerr << "kc import: " << file.input_path.string() << ": "
                      << file.failure->message << '\n';
          } else if (!quiet) {
            const auto& result = *file.result;
            std::cout << (result.source_created ? "New source "
                          : (result.version_created ? "New revision " : "Unchanged "))
                      << result.source.display_name << " as "
                      << result.source.source_id.value << " ("
                      << result.version.source_version_id.value << ")";
            if (result.deduplicated) {
              std::cout << "; reused retained bytes";
            }
            if (result.restored) {
              std::cout << "; restored historical content as latest";
            }
            if (result.source.handwritten) {
              std::cout << "; handwritten";
            }
            std::cout << '\n';
          }
          if (!file.failure && !quiet && file.result->handwriting_app_producer) {
            // Only a hint: typed PDFs from an iPad have the same producer, so
            // the trust setting is left for the user to change.
            const auto& result = *file.result;
            std::cerr << "kc import: warning: " << result.source.display_name
                      << " was written by \"" << *result.handwriting_app_producer
                      << "\", as handwriting apps such as Goodnotes do.\n"
                         "If it is handwritten, mark it so every page is read with handwriting "
                         "OCR and reviewed:\n  kc import --handwritten --source "
                      << result.source.source_id.value << ' '
                      << terminal_argument(kc::domain::path_to_utf8(file.input_path)) << '\n';
          }
        }
      }
      return exit_code;
    } catch (const kc::source_import::ImportError& error) {
      const auto unavailable =
          error.kind() == kc::source_import::ImportErrorKind::unavailable_input;
      const auto state_error =
          error.kind() == kc::source_import::ImportErrorKind::state_error;
      const auto code = unavailable ? "source_unavailable" : "invalid_import";
      if (json_output) {
        std::cout << error_json(
                         "import", state_error ? "state_error" : code, error.what())
                         .dump()
                  << '\n';
      } else {
        std::cerr << "kc import: " << error.what() << '\n';
      }
      return state_error ? 6 : (unavailable ? 3 : 2);
    } catch (const std::exception& error) {
      if (json_output) {
        std::cout << error_json("import", "internal_error", error.what()).dump()
                  << '\n';
      } else {
        std::cerr << "kc import: unexpected error: " << error.what() << '\n';
      }
      return 6;
    }
  }

  if (*extract_command) {
    try {
      if (project_option->count() == 0U) {
        const auto discovered =
            find_project_root(std::filesystem::current_path());
        if (!discovered) {
          throw kc::extraction::ExtractionError(
              kc::extraction::ExtractionErrorKind::invalid_project,
              "no kc.json found in the current directory or its parents; run 'kc init' first");
        }
        project = *discovered;
      }

      kc::extraction::Extractor extractor(project);
      const kc::domain::SourceId extract_source{extract_source_id};
      const auto result =
          retry_failed ? extractor.retry_failed_pages(extract_source)
                       : extractor.extract(extract_source, force_extraction, review_override,
                                           ocr_override);
      if (!json_output && !quiet && retry_failed && !result.reused) {
        std::cout << "Rechecked " << result.retried_pages << " failed page(s); "
                  << result.retried_pages - result.failed_pages << " no longer failed.\n";
      }
      if (!json_output && !quiet) {
        const auto pending = std::ranges::count_if(result.pages, [](const auto& page) {
          return kc::domain::needs_extraction_review(page.text_status, page.require_review);
        });
        const auto blank = std::ranges::count(result.pages, kc::domain::TextStatus::blank,
                                              &kc::domain::ExtractedPage::text_status);
        if (blank > 0) std::cout << blank << " page(s) are blank and need no review.\n";
        if (pending > 0) {
          std::cout << pending << " page(s) need review before compilation. "
                    << "Run 'kc review extraction " << result.source_id.value << "'.\n";
        }
      }
      if (result.failed_pages != 0U) {
        if (json_output) {
          std::cout << extraction_failure_json(result).dump() << '\n';
        } else {
          std::cerr << "kc extract: " << result.failed_pages
                    << " page(s) failed OCR; failed page state was retained\n";
          if (!result.ocr_error.empty()) std::cerr << result.ocr_error << '\n';
          if (!retry_failed) {
            std::cerr << "To recheck only those pages, keeping reviewed ones, run: kc extract "
                      << result.source_id.value << " --retry-failed\n";
          }
          std::cerr << "Or type their text: kc review extraction " << result.source_id.value
                    << " --export-dir DIR\n";
        }
        return 4;
      }

      if (json_output) {
        std::cout << extraction_success_json(result).dump() << '\n';
      } else if (!quiet) {
        if (retry_failed && result.reused) {
          std::cout << "No failed pages to recheck in " << result.source_id.value << '\n';
        } else {
          std::cout << (result.reused ? "Found " : retry_failed ? "Updated " : "Extracted ")
                    << result.pages.size() << " page(s) for " << result.source_id.value << '\n';
        }
      }
      return 0;
    } catch (const kc::extraction::ExtractionError& error) {
      const auto kind = error.kind();
      const auto exit_code =
          kind == kc::extraction::ExtractionErrorKind::invalid_project
              ? 2
              : kind == kc::extraction::ExtractionErrorKind::source_not_found ||
                        kind == kc::extraction::ExtractionErrorKind::invalid_state
                    ? 3
                    : kind == kc::extraction::ExtractionErrorKind::adapter_error
                          ? 4
                          : 6;
      const auto code =
          kind == kc::extraction::ExtractionErrorKind::invalid_project
              ? "invalid_project"
              : kind == kc::extraction::ExtractionErrorKind::source_not_found
                    ? "source_not_found"
                    : kind == kc::extraction::ExtractionErrorKind::invalid_state
                          ? "invalid_state"
                    : kind == kc::extraction::ExtractionErrorKind::adapter_error
                          ? "adapter_failed"
                          : "state_error";
      if (json_output) {
        std::cout << error_json("extract", code, error.what()).dump() << '\n';
      } else {
        std::cerr << "kc extract: " << error.what() << '\n';
      }
      return exit_code;
    } catch (const std::exception& error) {
      if (json_output) {
        std::cout << error_json("extract", "internal_error", error.what()).dump()
                  << '\n';
      } else {
        std::cerr << "kc extract: unexpected error: " << error.what() << '\n';
      }
      return 6;
    }
  }

  if (*review_extraction_command) {
    try {
      discover_review_project_if_unspecified(project, *project_option,
                                             "review extraction");
      kc::review::ReviewService reviewer(project);
      const kc::domain::SourceId source_id{review_source_id};
      if (batch_export_option->count() != 0U) {
        const auto exported = reviewer.export_pending_pages(source_id, batch_export_directory);
        const auto submit_command = project_command(project) + " review extraction " +
                                    source_id.value + " --submit-dir " +
                                    terminal_argument(kc::domain::path_to_utf8(exported.directory));
        if (json_output) {
          std::cout << batch_export_json(exported, submit_command).dump() << '\n';
        } else if (!quiet) {
          if (exported.pages.empty()) {
            std::cout << "No pages need review.\n";
          } else {
            std::cout << "Exported " << exported.pages.size() << " page(s) to "
                      << kc::domain::path_to_utf8(exported.directory)
                      << "\nOptional: have a local model suggest corrections first:\n"
                      << project_command(project) << " review extraction " << source_id.value
                      << " --suggest-dir "
                      << terminal_argument(kc::domain::path_to_utf8(exported.directory))
                      << "\nEdit each page-NNNN.txt beside its page-NNNN.png, then run:\n"
                      << submit_command
                      << "\nUnedited pages stay pending; add --accept-unchanged to accept them as is.\n";
          }
        }
        return 0;
      }
      if (batch_suggest_option->count() != 0U) {
        auto model_config = reviewer.ollama_config();
        if (suggestion_model.empty()) suggestion_model = model_config.vision_model;
        model_config.model = suggestion_model;
        kc::models::OllamaLanguageModel model(std::move(model_config));
        // A run takes many minutes, so report each page as it finishes. Use
        // stderr to keep JSON output on stdout parseable.
        const auto results = reviewer.suggest_exported_pages(
            source_id, batch_suggest_directory, model, [&](const auto& page) {
              if (page.error) {
                std::cerr << "kc review extraction: page " << page.page_number << ": "
                          << *page.error << '\n';
              } else if (!quiet && page.outcome == kc::review::SuggestionOutcome::suggested) {
                std::cerr << "page " << page.page_number << " suggested, " << page.flags.size()
                          << " line(s) to check first\n";
              }
              // Also for suggestions from an earlier run, which are compared again.
              if (!quiet && !page.unchecked.empty()) {
                std::cerr << "page " << page.page_number
                          << (page.unchecked.page
                                  ? " has too much text to compare with OCR; check every line\n"
                                  : " has too much text to compare fully; review.html shows what "
                                    "was not checked\n");
              }
            });
        const auto count = [&](const kc::review::SuggestionOutcome outcome) {
          return std::ranges::count(results, outcome, &kc::review::PageSuggestionResult::outcome);
        };
        using Outcome = kc::review::SuggestionOutcome;
        const auto directory =
            std::filesystem::absolute(batch_suggest_directory).lexically_normal();
        std::optional<std::string> review_path;
        if (count(Outcome::suggested) + count(Outcome::already_suggested) != 0) {
          review_path = kc::domain::path_to_utf8(directory / kc::review::suggestion_review_name);
        }
        if (json_output) {
          std::cout << batch_suggest_json(source_id, suggestion_model, review_path, results).dump() << '\n';
        } else if (!quiet) {
          std::cout << count(Outcome::suggested) << " suggested, " << count(Outcome::already_suggested)
                    << " already suggested, " << count(Outcome::not_needed) << " not needed, "
                    << count(Outcome::blank) << " blank, "
                    << count(Outcome::failed) << " failed, " << count(Outcome::not_attempted)
                    << " not attempted\n";
          if (review_path) {
            std::cout << "Nothing is accepted yet. Open this file to compare each page with its "
                         "suggestion:\n"
                    << *review_path
                    << "\nThe model can silently correct what you wrote. Check highlighted lines "
                       "first, but\nread the others too. Then accept the pages that match:\n"
                    << project_command(project) << " review extraction " << source_id.value
                    << " --submit-dir "
                    << terminal_argument(kc::domain::path_to_utf8(directory))
                    << " --accept-suggestions PAGE,PAGE\n";
          }
        }
        if (count(Outcome::failed) + count(Outcome::not_attempted) == 0) return 0;
        if (!json_output) {
          std::cerr << "kc review extraction: run the command again to retry these pages; "
                       "if the model is missing, run: ollama pull "
                    << suggestion_model
                    << " (or set providers.llm.ollama.vision_model in kc.json)\n";
        }
        return 4;
      }
      if (batch_submit_option->count() != 0U) {
        const auto results = reviewer.submit_exported_pages(source_id, batch_submit_directory,
                                                            accept_unchanged_drafts,
                                                            accepted_suggestions);
        int exit_code = 0;
        for (const auto& page : results) {
          if (page.failure) exit_code = std::max(exit_code, review_exit_code(page.failure->kind));
        }
        if (json_output) {
          std::cout << batch_submit_json(source_id, results).dump() << '\n';
          return exit_code;
        }
        const auto count = [&](const kc::review::BatchPageOutcome outcome) {
          return std::ranges::count(results, outcome, &kc::review::BatchPageResult::outcome);
        };
        for (const auto& page : results) {
          if (page.failure) {
            std::cerr << "kc review extraction: page " << page.page_number << ": "
                      << page.failure->message << '\n';
          }
        }
        if (!quiet) {
          using Outcome = kc::review::BatchPageOutcome;
          std::cout << count(Outcome::corrected) << " corrected, " << count(Outcome::accepted)
                    << " accepted unchanged, " << count(Outcome::suggestion_accepted)
                    << " suggestions accepted, " << count(Outcome::already_reviewed)
                    << " already reviewed, " << count(Outcome::unedited)
                    << " unedited (not submitted), " << count(Outcome::failed) << " failed\n";
        }
        return exit_code;
      }
      std::optional<kc::review::PageCorrectionResult> correction;
      std::optional<kc::review::PageCorrectionPreview> correction_preview;
      const auto has_inline_correction = correction_text_option->count() != 0U;
      const auto has_file_correction = correction_file_option->count() != 0U;
      const auto expected_draft = expected_draft_option->count() == 0U
                                      ? std::optional<std::string>{}
                                      : std::optional<std::string>{expected_draft_sha256};
      if (preview_correction && !has_inline_correction && !has_file_correction) {
        throw kc::review::ReviewError(kc::review::ReviewErrorKind::invalid_input,
                                      "--preview requires --text or --text-file");
      }
      if (expected_draft && !preview_correction && !accept_extraction_text &&
          !has_inline_correction && !has_file_correction) {
        throw kc::review::ReviewError(kc::review::ReviewErrorKind::invalid_input,
            "--expect-text-sha256 requires --text, --text-file, or --accept");
      }
      if (has_inline_correction || has_file_correction) {
        auto text = has_file_correction
                        ? read_correction_file(correction_text_file)
                        : correction_text;
        if (preview_correction) {
          correction_preview = reviewer.preview_page_correction(
              source_id, review_page_number, text, expected_draft);
        } else {
          correction = reviewer.correct_page_text(
              source_id, review_page_number, std::move(text), std::nullopt, expected_draft);
        }
      }

      if (accept_extraction_text) correction = reviewer.accept_page_text(
          source_id, review_page_number, expected_draft);
      std::optional<std::filesystem::path> opened_image;
      const auto review = reviewer.review_extraction(
          kc::domain::SourceId{review_source_id});
      const auto selected_page = review_page_option->count() == 0U
                                     ? std::optional<std::uint32_t>{}
                                     : std::optional<std::uint32_t>{
                                           review_page_number};
      if (selected_page &&
          std::ranges::none_of(review.pages, [&](const auto& page) {
            return page.page_number == *selected_page;
          })) {
        throw kc::review::ReviewError(
            kc::review::ReviewErrorKind::page_not_found,
            "source version has no extracted page " +
                std::to_string(*selected_page));
      }

      // Export from the same verified snapshot shown and opened, and print
      // its hash so later preview/submit commands are bound to it. Write it
      // before opening the image so a refused export opens no viewer.
      std::optional<std::filesystem::path> draft_path;
      std::optional<std::string> draft_sha256;
      if (draft_output_option->count() != 0U) {
        const auto page = std::ranges::find_if(review.pages, [&](const auto& item) {
          return item.page_number == review_page_number;
        });
        draft_path = std::filesystem::absolute(draft_output_file);
        write_new_draft_file(*draft_path, page->text);
        draft_sha256 = kc::source_import::sha256_text(page->text);
      }
      if (open_extraction_image) {
        const auto page = std::ranges::find_if(review.pages, [&](const auto& item) {
          return item.page_number == review_page_number;
        });
        kc::extraction::LocalCommandRunner runner;
        opened_image = reviewer.open_page_image(*page, runner);
      }

      const auto page_command = project_command(project) + " review extraction " +
                                review.source_id.value + " --page " +
                                std::to_string(review_page_number);
      // Copyable next steps for the export → edit → preview → submit loop.
      const auto next_steps = [&](const std::filesystem::path& file, const std::string& hash) {
        const auto edit = " --text-file " + terminal_argument(kc::domain::path_to_utf8(file)) +
                          " --expect-text-sha256 " + hash;
        return nlohmann::json{{"preview", page_command + edit + " --preview"},
                              {"submit", page_command + edit},
                              {"accept_unchanged", page_command + " --accept --expect-text-sha256 " + hash}};
      };

      if (json_output) {
        auto output = extraction_review_success_json(review, correction, selected_page, project);
        output["result"]["opened_image"] = opened_image
            ? nlohmann::json(kc::domain::path_to_utf8(*opened_image)) : nlohmann::json(nullptr);
        if (draft_path) {
          output["result"]["draft"] = {{"path", kc::domain::path_to_utf8(*draft_path)},
                                       {"text_sha256", *draft_sha256},
                                       {"commands", next_steps(*draft_path, *draft_sha256)}};
        }
        if (correction_preview) {
          auto preview = correction_preview_json(*correction_preview);
          if (has_file_correction) {
            preview["submit_command"] = next_steps(std::filesystem::absolute(correction_text_file),
                                                   correction_preview->draft_text_sha256)["submit"];
          }
          output["result"]["correction_preview"] = std::move(preview);
        }
        std::cout << output.dump() << '\n';
      } else if (!quiet && correction_preview) {
        // A preview replaces the full text dump with the change itself, kept
        // beside the image path and the provenance a submission preserves.
        const auto& preview = *correction_preview;
        const auto& page = preview.page;
        std::cout << "Correction preview (not submitted): " << review.display_name << " ("
                  << review.source_id.value << ")\n"
                  << "\nPage " << page.page_number << " [" << kc::domain::to_string(page.text_status)
                  << (preview.compile_eligible_now ? ", eligible for compilation" : ", excluded from compilation")
                  << "]\nExtraction method: " << kc::domain::to_string(page.extraction_method)
                  << " (kept on submission)\nImage: "
                  << (page.image_path ? kc::domain::path_to_utf8(std::filesystem::absolute(project / *page.image_path))
                                      : "unavailable for this source")
                  << "\nDraft text SHA-256: " << preview.draft_text_sha256 << '\n';
        if (page.image_path && !open_extraction_image) {
          std::cout << "Open image: " << page_command << " --open-image\n";
        }
        std::cout << "\n" << (preview.unchanged
                                  ? "No text changes; submitting records the draft as reviewed unchanged.\n"
                                  : "Changes from draft:\n" + preview.diff);
        std::cout << "\nAfter submission: reviewed, eligible for compilation"
                  << (preview.creates_new_page_identity
                          ? "; cited draft is retained and a new current page is created"
                          : "")
                  << ".\n";
        if (has_file_correction) {
          std::cout << "Submit: " << next_steps(std::filesystem::absolute(correction_text_file),
                                                preview.draft_text_sha256)["submit"].get<std::string>()
                    << '\n';
        } else {
          std::cout << "Submit: rerun without --preview and with --expect-text-sha256 "
                    << preview.draft_text_sha256 << '\n';
        }
      } else if (!quiet && draft_path) {
        std::cout << "Wrote page " << review_page_number << " draft of " << review.display_name
                  << " to " << kc::domain::path_to_utf8(*draft_path)
                  << "\nDraft text SHA-256: " << *draft_sha256 << '\n';
        const auto page = std::ranges::find_if(review.pages, [&](const auto& item) {
          return item.page_number == review_page_number;
        });
        std::cout << "Status: " << kc::domain::to_string(page->text_status)
                  << "; extraction method: " << kc::domain::to_string(page->extraction_method) << '\n';
        if (page->image_path) {
          std::cout << "Image: " << kc::domain::path_to_utf8(std::filesystem::absolute(project / *page->image_path)) << '\n';
          if (!open_extraction_image) std::cout << "Open image: " << page_command << " --open-image\n";
        }
        const auto commands = next_steps(*draft_path, *draft_sha256);
        std::cout << "\nEdit the file while comparing it with the image, then:\n"
                  << "Preview: " << commands["preview"].get<std::string>() << '\n'
                  << "Submit:  " << commands["submit"].get<std::string>() << '\n'
                  << "Or accept the draft unchanged: " << commands["accept_unchanged"].get<std::string>() << '\n';
      } else if (!quiet) {
        std::cout << "Extraction review: " << review.display_name << " ("
                  << review.source_id.value << ")\n";
        if (correction) {
          std::cout << (accept_extraction_text ? "Accepted unchanged text on page " : "Corrected page ") << correction->page_number
                    << " and marked it reviewed.\n";
        }
        for (const auto& page : review.pages) {
          if (selected_page && page.page_number != *selected_page) {
            continue;
          }
          std::cout << "\nPage " << page.page_number << " ["
                    << kc::domain::to_string(page.text_status);
          if (kc::domain::needs_extraction_review(page.text_status, page.require_review)) {
            std::cout << ", needs review";
          }
          std::cout << "]\n"
                    << "Extraction method: " << kc::domain::to_string(page.extraction_method) << '\n'
                    << "Image: "
                    << (page.image_path ? kc::domain::path_to_utf8(std::filesystem::absolute(project / *page.image_path))
                                        : "unavailable for this source")
                    << "\nExtracted text:\n"
                    << page.text << '\n';
          if (page.image_path) std::cout << "Open image: " << project_command(project) << " review extraction " << review.source_id.value
              << " --page " << page.page_number << " --open-image\n";
        }
      }
      return 0;
    } catch (const kc::review::ReviewError& error) {
      const auto kind = error.kind();
      if (json_output) {
        std::cout << error_json("review extraction", review_error_code(kind),
                                error.what())
                         .dump()
                  << '\n';
      } else {
        std::cerr << "kc review extraction: " << error.what() << '\n';
      }
      return review_exit_code(kind);
    } catch (const std::exception& error) {
      if (json_output) {
        std::cout << error_json("review extraction", "internal_error",
                                error.what())
                         .dump()
                  << '\n';
      } else {
        std::cerr << "kc review extraction: unexpected error: "
                  << error.what() << '\n';
      }
      return 6;
    }
  }

  if (*concepts_command || (*compile_command && (all_from_option->count() != 0U ||
                                                  concepts_file_option->count() != 0U))) {
    const std::string command = *concepts_command ? "concepts" : "compile";
    try {
      if (project_option->count() == 0U) {
        const auto discovered = find_project_root(std::filesystem::current_path());
        if (!discovered) {
          throw kc::compiler::CompilerError(
              kc::compiler::CompilerErrorKind::invalid_project,
              "no kc.json found in the current directory or its parents; run 'kc init' first");
        }
        project = *discovered;
      }
      const bool has_output_file = *concepts_command && !concepts_output_file.empty();
      if (has_output_file) require_new_file(concepts_output_file);

      kc::compiler::Compiler compiler(project);
      // Discovery and compiling take minutes; report each step on stderr so
      // JSON on stdout stays parseable.
      const auto on_window = [&](const kc::compiler::DiscoveryWindow& window) {
        if (window.error) {
          std::cerr << "kc " << command << ": pages " << page_list(window.pages) << ": "
                    << *window.error << '\n';
        } else if (!quiet) {
          std::cerr << "read pages " << page_list(window.pages) << '\n';
        }
      };

      std::optional<kc::compiler::ConceptDiscoveryResult> discovery;
      if (*concepts_command || all_from_option->count() != 0U) {
        discovery = compiler.discover_concepts(
            kc::domain::SourceId{*concepts_command ? concepts_source_id : compile_all_from}, on_window);
      }

      if (*concepts_command) {
        const auto document = kc::compiler::concept_list_json(*discovery);
        if (has_output_file) write_new_file(concepts_output_file, document.dump(2) + "\n");
        const auto exit_code = discovery_exit_code(*discovery);
        if (json_output) {
          nlohmann::json output{{"ok", exit_code == 0}, {"command", "concepts"}, {"result", document}};
          if (exit_code != 0) {
            output["error"] = {{"code", "batch_incomplete"},
                               {"message", "some pages could not be read by the model; run again"}};
          }
          std::cout << output.dump() << '\n';
        } else if (!quiet) {
          print_discovery(*discovery);
          if (exit_code != 0) {
            std::cout << "Some pages could not be read by the model. The list is incomplete; run again.\n";
          }
          std::cout << "Nothing was compiled. "
                    << (has_output_file
                            ? "Edit the list if you like, then compile it:\n" + project_command(project) +
                                  " compile --concepts-file " +
                                  terminal_argument(kc::domain::path_to_utf8(
                                      std::filesystem::absolute(concepts_output_file)))
                            : "Compile them all with:\n" + project_command(project) +
                                  " compile --all-from " + discovery->source_id.value)
                    << '\n';
        }
        return exit_code;
      }

      kc::domain::SourceId source_id;
      std::vector<kc::compiler::ConceptCandidate> candidates;
      std::optional<kc::domain::SourceVersionId> expected_version;
      if (discovery) {
        if (!discovery->complete()) {
          // Compiling from a partial list would silently leave concepts out.
          const auto exit_code = discovery_exit_code(*discovery);
          if (json_output) {
            std::cout << nlohmann::json{{"ok", false}, {"command", "compile"},
                                        {"result", {{"discovery", kc::compiler::concept_list_json(*discovery)},
                                                    {"concepts", nlohmann::json::array()}}},
                                        {"error", {{"code", "batch_incomplete"},
                                                   {"message", "concept discovery was incomplete; nothing was compiled"}}}}
                             .dump()
                      << '\n';
          } else {
            std::cerr << "kc compile: concept discovery was incomplete; nothing was compiled. Run it again.\n";
          }
          return exit_code;
        }
        if (!json_output && !quiet) print_discovery(*discovery);
        source_id = discovery->source_id;
        expected_version = discovery->source_version_id;
        for (const auto& entry : discovery->concepts) candidates.push_back({entry.title, entry.pages});
      } else {
        auto list = kc::compiler::parse_concept_list(read_json_file(compile_concepts_file));
        source_id = std::move(list.source_id);
        expected_version = std::move(list.source_version_id);
        candidates = std::move(list.concepts);
      }

      const auto items = compiler.compile_concepts(
          source_id, candidates, expected_version, [&](const kc::compiler::BulkCompileItem& item) {
            if (item.outcome == kc::compiler::BulkCompileOutcome::failed) {
              std::cerr << "kc compile: " << item.title << ": " << item.error << '\n';
            } else if (!quiet) {
              std::cerr << kc::compiler::to_string(item.outcome) << "  " << item.title << '\n';
            }
          });
      // A source change makes the rest of the list stale. Report that, not a
      // retryable failure: rerunning the same list would be refused.
      const auto stale = std::ranges::find_if(items, [](const kc::compiler::BulkCompileItem& item) {
        return item.error_kind == kc::compiler::CompilerErrorKind::invalid_state;
      });
      const auto exit_code = stale != items.end() ? 3 : bulk_compile_exit_code(items);
      const auto count = [&](const kc::compiler::BulkCompileOutcome outcome) {
        return std::ranges::count(items, outcome, &kc::compiler::BulkCompileItem::outcome);
      };
      using Outcome = kc::compiler::BulkCompileOutcome;
      if (json_output) {
        nlohmann::json output{
            {"ok", exit_code == 0},
            {"command", "compile"},
            {"result", {{"source_id", source_id.value},
                        {"source_version_id", expected_version ? nlohmann::json(expected_version->value)
                                                               : nlohmann::json(nullptr)},
                        {"discovery", discovery ? kc::compiler::concept_list_json(*discovery)
                                                : nlohmann::json(nullptr)},
                        {"concepts", bulk_compile_items_json(items)}}}};
        if (stale != items.end()) {
          output["error"] = {{"code", "stale_concept_list"}, {"message", stale->error}};
        } else if (exit_code != 0) {
          output["error"] = {{"code", "batch_incomplete"},
                             {"message", "some concepts were not compiled; rerun to retry them"}};
        }
        std::cout << output.dump() << '\n';
      } else if (!quiet) {
        std::cout << count(Outcome::proposed) << " proposed, " << count(Outcome::already_open)
                  << " already open, " << count(Outcome::failed) << " failed, "
                  << count(Outcome::not_attempted) << " not attempted. The vault is unchanged.\n";
        if (stale != items.end()) {
          std::cout << "Stopped: the concept list is stale. " << stale->error << '\n';
        } else if (count(Outcome::failed) + count(Outcome::not_attempted) != 0) {
          std::cout << "Rerun the same command to retry; concepts with open proposals are skipped.\n";
        }
        if (count(Outcome::proposed) + count(Outcome::already_open) != 0) {
          std::cout << "Review every pending proposal together:\n"
                    << project_command(project) << " proposal preview --all-pending --review-file review.md\n";
        }
      }
      return exit_code;
    } catch (const InputError& error) {
      if (json_output) {
        std::cout << error_json(command, "invalid_input", error.what()).dump() << '\n';
      } else {
        std::cerr << "kc " << command << ": " << error.what() << '\n';
      }
      return 2;
    } catch (const kc::compiler::CompilerError& error) {
      if (json_output) {
        // In bulk commands, invalid_state always means the source changed
        // under the concept list or discovery.
        const auto code = error.kind() == kc::compiler::CompilerErrorKind::invalid_state
                              ? std::string_view("stale_concept_list")
                              : compiler_error_code(error.kind());
        std::cout << error_json(command, code, error.what()).dump() << '\n';
      } else {
        std::cerr << "kc " << command << ": " << error.what() << '\n';
      }
      return compiler_exit_code(error.kind());
    } catch (const std::exception& error) {
      if (json_output) {
        std::cout << error_json(command, "internal_error", error.what()).dump() << '\n';
      } else {
        std::cerr << "kc " << command << ": unexpected error: " << error.what() << '\n';
      }
      return 6;
    }
  }

  if (*compile_command) {
    try {
      if (project_option->count() == 0U) {
        const auto discovered =
            find_project_root(std::filesystem::current_path());
        if (!discovered) {
          throw kc::compiler::CompilerError(
              kc::compiler::CompilerErrorKind::invalid_project,
              "no kc.json found in the current directory or its parents; "
              "run 'kc init' first");
        }
        project = *discovered;
      }

      kc::compiler::CompileOptions options{.concept_title = concept_title, .regenerate = regenerate_concept};
      options.source_ids.reserve(compile_source_ids.size());
      for (auto& source_id : compile_source_ids) {
        options.source_ids.push_back({std::move(source_id)});
      }
      kc::compiler::Compiler compiler(project);
      const auto result = compiler.compile(options);
      if (json_output) {
        std::cout << compile_success_json(result).dump() << '\n';
      } else if (!quiet) {
        std::cout << "Created pending proposal " << result.proposal_id.value
                  << " from " << result.selected_page_count
                  << " relevant page(s)\n";
      }
      return 0;
    } catch (const kc::compiler::CompilerError& error) {
      const auto kind = error.kind();
      if (json_output) {
        std::cout
            << error_json("compile", compiler_error_code(kind), error.what())
                   .dump()
            << '\n';
      } else {
        std::cerr << "kc compile: " << error.what() << '\n';
      }
      return compiler_exit_code(kind);
    } catch (const std::exception& error) {
      if (json_output) {
        std::cout << error_json("compile", "internal_error", error.what()).dump()
                  << '\n';
      } else {
        std::cerr << "kc compile: unexpected error: " << error.what() << '\n';
      }
      return 6;
    }
  }

  if (*proposal_list_command) {
    try {
      discover_review_project_if_unspecified(project, *project_option,
                                             "proposal list");
      std::optional<kc::domain::ProposalStatus> status;
      if (!proposal_list_status.empty()) {
        status = parse_proposal_status(proposal_list_status);
      }
      kc::review::ReviewService reviewer(project);
      const auto proposals = reviewer.list_proposals(status);
      if (json_output) {
        std::cout << proposal_list_success_json(proposals).dump() << '\n';
      } else if (!quiet) {
        if (proposals.empty()) {
          std::cout << "No proposals found.\n";
        }
        for (const auto& proposal : proposals) {
          std::cout << proposal.proposal_id.value << "  "
                    << kc::domain::to_string(proposal.status) << "  "
                    << kc::domain::to_string(proposal.operation) << "  "
                    << proposal.title << '\n';
        }
      }
      return 0;
    } catch (const kc::review::ReviewError& error) {
      const auto kind = error.kind();
      if (json_output) {
        std::cout << error_json("proposal list", review_error_code(kind),
                                error.what())
                         .dump()
                  << '\n';
      } else {
        std::cerr << "kc proposal list: " << error.what() << '\n';
      }
      return review_exit_code(kind);
    } catch (const std::exception& error) {
      if (json_output) {
        std::cout << error_json("proposal list", "internal_error", error.what())
                         .dump()
                  << '\n';
      } else {
        std::cerr << "kc proposal list: unexpected error: " << error.what()
                  << '\n';
      }
      return 6;
    }
  }

  if (*history_command || *restore_command || *recover_command) {
    const std::string command = *history_command ? "history" : *restore_command ? "restore" : "recover";
    try {
      discover_project_if_unspecified(project,*project_option,command);
      nlohmann::json result;
      if (*recover_command) {
        if (keep_user_file) kc::storage::keep_recovery_conflicts(std::filesystem::absolute(project));
        // Opening state performs automatic recovery under its write lock.
        kc::vault::VaultWriter writer(project);
        static_cast<void>(writer.history());
        result = {{"recovered",true},{"kept_user_file",keep_user_file},{"inventory",writer.recovery_inventory()}};
      } else {
        kc::vault::VaultWriter writer(project);
        if (*history_command) {
          result = writer.history(history_article.empty() ? std::nullopt : std::optional<kc::domain::ArticleId>{{history_article}});
        } else if (restore_token.empty()) {
          result = writer.restore_preview(kc::domain::RunId{restore_run_id});
        } else {
          const auto restored = writer.restore(kc::domain::RunId{restore_run_id},restore_token);
          result = {{"restore_run_id",restored.value},{"apply_run_id",restore_run_id}};
        }
      }
      if (json_output) std::cout << nlohmann::json{{"ok",true},{"command",command},{"result",result}}.dump() << '\n';
      else if (!quiet) {
        if (*restore_command && restore_token.empty()) {
          std::cout << "Restore destination: " << result.at("destination").get<std::string>()
              << "\nExact historical Markdown\n" << result.at("after").get<std::string>()
              << "\nRestore diff (includes removal of current user edits)\n" << result.at("diff").get<std::string>()
              << "\nRestore exact preview: " << project_command(project) << " restore " << restore_run_id
              << " --preview " << result.at("preview_sha256").get<std::string>() << '\n';
        } else std::cout << result.dump(2) << '\n';
      }
      return 0;
    } catch (const kc::vault::VaultError& error) {
      if (json_output) std::cout << error_json(command,vault_error_code(error.kind()),error.what()).dump() << '\n';
      else std::cerr << "kc " << command << ": " << error.what() << '\n';
      return vault_exit_code(error.kind());
    } catch (const std::exception& error) {
      if (json_output) std::cout << error_json(command,"state_error",error.what()).dump() << '\n';
      else std::cerr << "kc " << command << ": " << error.what() << '\n';
      return 6;
    }
  }

  if (*vault_check_command || *vault_reindex_command) {
    const std::string command = *vault_check_command ? "vault check" : "vault reindex";
    try {
      discover_project_if_unspecified(project, *project_option, command);
      return *vault_check_command ? kc::cli::run_vault_check(project, json_output, quiet)
                                  : kc::cli::run_vault_reindex(project, json_output, quiet);
    } catch (const kc::vault::VaultError& error) {
      if (json_output) std::cout << error_json(command, vault_error_code(error.kind()), error.what()).dump() << '\n';
      else std::cerr << "kc " << command << ": " << error.what() << '\n';
      return vault_exit_code(error.kind());
    } catch (const std::exception& error) {
      if (json_output) std::cout << error_json(command, "state_error", error.what()).dump() << '\n';
      else std::cerr << "kc " << command << ": " << error.what() << '\n';
      return 6;
    }
  }

  if (*proposal_preview_command) {
    try {
      discover_project_if_unspecified(project, *project_option, "proposal preview");
      if (preview_all_pending) {
        if (!batch_review_file.empty()) require_new_file(batch_review_file);
        const auto batch = kc::vault::PreviewService(project).preview_pending();
        const auto approve = project_command(project) + " proposal approve --all-pending --preview " + batch.token;
        if (!batch_review_file.empty()) {
          write_new_file(batch_review_file, batch_review_markdown(batch, approve));
        }
        if (json_output) {
          auto result = kc::vault::batch_preview_json(batch);
          result["review_file"] = batch_review_file.empty()
              ? nlohmann::json(nullptr)
              : nlohmann::json(kc::domain::path_to_utf8(std::filesystem::absolute(batch_review_file)));
          std::cout << nlohmann::json{{"ok", true}, {"command", "proposal preview"}, {"result", result}}.dump()
                    << '\n';
        } else if (!quiet) {
          if (batch.proposals.empty() && batch.excluded.empty()) std::cout << "No pending proposals.\n";
          for (const auto& preview : batch.proposals) {
            std::cout << batch_summary_line(preview) << '\n';
            // With a review file the diffs are there; the terminal keeps the summary.
            if (batch_review_file.empty()) std::cout << preview.diff << '\n';
          }
          for (const auto& preview : batch.excluded) {
            std::cout << "Excluded " << preview.proposal_id.value << ": " << preview.issues.front().message
                      << "\n  Fix or reject it: " << project_command(project) << " proposal reject "
                      << preview.proposal_id.value << '\n';
          }
          if (!batch_review_file.empty()) {
            std::cout << "Wrote every article and diff to "
                      << kc::domain::path_to_utf8(std::filesystem::absolute(batch_review_file)) << '\n';
          }
          if (!batch.proposals.empty()) {
            std::cout << "Review only: nothing is approved. Reject any you don't want, preview again, "
                         "then approve this exact batch:\n" << approve << '\n';
          }
        }
        return 0;
      }
      const auto preview = kc::vault::PreviewService(project).preview(
          kc::domain::ProposalId{preview_proposal_id}, {.allow_overwrite_user_file = preview_overwrite});
      if (json_output) {
        nlohmann::json output{{"ok",preview.valid},{"command","proposal preview"},
                             {"result",{{"preview",kc::vault::preview_json(preview)}}}};
        if (!preview.valid) output["error"] = {{"code","validation_failed"},{"message",preview.issues.front().message}};
        std::cout << output.dump() << '\n';
      } else if (!quiet) print_preview(preview, project);
      return preview.valid ? 0 : 5;
    } catch (const InputError& error) {
      if (json_output) std::cout << error_json("proposal preview", "invalid_input", error.what()).dump() << '\n';
      else std::cerr << "kc proposal preview: " << error.what() << '\n';
      return 2;
    } catch (const kc::vault::VaultError& error) {
      if (json_output) std::cout << error_json("proposal preview", vault_error_code(error.kind()), error.what()).dump() << '\n';
      else std::cerr << "kc proposal preview: " << error.what() << '\n';
      return vault_exit_code(error.kind());
    } catch (const std::exception& error) {
      if (json_output) std::cout << error_json("proposal preview", "internal_error", error.what()).dump() << '\n';
      else std::cerr << "kc proposal preview: " << error.what() << '\n';
      return 6;
    }
  }

  if (*revoke_command) {
    try {
      discover_review_project_if_unspecified(project, *project_option, "proposal revoke");
      kc::review::ReviewService(project).revoke_approval(kc::domain::ProposalId{revoke_proposal_id});
      if (json_output) std::cout << nlohmann::json{{"ok",true},{"command","proposal revoke"},
          {"result",{{"proposal_id",revoke_proposal_id},{"status","pending"}}}}.dump() << '\n';
      else if (!quiet) std::cout << "Revoked approval; proposal is pending and the vault is unchanged\n";
      return 0;
    } catch (const kc::review::ReviewError& error) {
      if (json_output) std::cout << error_json("proposal revoke",review_error_code(error.kind()),error.what()).dump() << '\n';
      else std::cerr << "kc proposal revoke: " << error.what() << '\n';
      return review_exit_code(error.kind());
    } catch (const std::exception& error) {
      if (json_output) std::cout << error_json("proposal revoke", "internal_error", error.what()).dump() << '\n';
      else std::cerr << "kc proposal revoke: " << error.what() << '\n';
      return 6;
    }
  }

  if (*proposal_show_command) {
    try {
      discover_review_project_if_unspecified(project, *project_option,
                                             "proposal show");
      kc::review::ReviewService reviewer(project);
      const auto review = reviewer.review_proposal(
          kc::domain::ProposalId{show_proposal_id}, {.allow_overwrite_user_file = preview_overwrite});
      if (json_output) {
        std::cout << proposal_review_success_json(review).dump() << '\n';
      } else if (!quiet) {
        std::cout << "Proposal " << review.summary.proposal_id.value << " ["
                  << kc::domain::to_string(review.summary.status) << "]\n"
                  << "Operation: "
                  << kc::domain::to_string(review.summary.operation) << "\n\n"
                  << "# " << review.proposal.article.title << '\n';
        if (review.update_changes) {
          const auto& changes = *review.update_changes;
          std::cout << "\nUpdate mode: " << changes.at("mode").get<std::string>()
                    << "\nBase revision: " << (changes.at("base_apply_run_id").is_null() ? "unrecorded" : changes.at("base_apply_run_id").get<std::string>())
                    << "\nRetained claims: " << changes.at("retained_claim_count")
                    << "\nRemoved claims (including changed claims):\n"
                    << changes.at("removed_claims").dump(2)
                    << "\nAdded claims (including replacement claims):\n"
                    << changes.at("added_claims").dump(2) << '\n';
        }
        for (const auto& section : review.proposal.sections) {
          std::cout << "\n## " << section.heading << '\n';
          for (const auto& block : section.blocks) {
            std::cout << (block.kind == kc::domain::BlockKind::bullet ? "- " : "")
                      << block.text;
            for (const auto& citation : block.citations) {
              std::cout << " [" << citation.page_id.value << ']';
            }
            std::cout << '\n';
          }
        }
        if (!review.proposal.related_concepts.empty()) {
          std::cout << "\n## Related concepts\n";
          for (const auto& related : review.proposal.related_concepts) {
            std::cout << "- [[" << related.title << "]] — "
                      << related.reason << '\n';
          }
        }
        print_preview(review.preview, project);
        std::cout << "\nCitation evidence\n";
        for (const auto& evidence : review.citation_evidence) {
          std::cout << "\n" << evidence.section_key << " block "
                    << evidence.block_index << ": \""
                    << evidence.citation.quote << "\"\n"
                    << "Source: " << evidence.source_name << ", page "
                    << evidence.page_number << " ["
                    << kc::domain::to_string(evidence.text_status) << "]\n"
                    << "Image: "
                    << (evidence.image_path
                            ? evidence.image_path->generic_string()
                            : "unavailable for this source")
                    << "\nExtracted text:\n"
                    << evidence.extracted_text << '\n';
        }
        std::cout << "\nReview only: no vault article was changed.\n";
      }
      return 0;
    } catch (const kc::review::ReviewError& error) {
      const auto kind = error.kind();
      if (json_output) {
        std::cout << error_json("proposal show", review_error_code(kind),
                                error.what())
                         .dump()
                  << '\n';
      } else {
        std::cerr << "kc proposal show: " << error.what() << '\n';
      }
      return review_exit_code(kind);
    } catch (const std::exception& error) {
      if (json_output) {
        std::cout << error_json("proposal show", "internal_error", error.what())
                         .dump()
                  << '\n';
      } else {
        std::cerr << "kc proposal show: unexpected error: " << error.what()
                  << '\n';
      }
      return 6;
    }
  }

  if (*approve_command) {
    try {
      discover_project_if_unspecified(project, *project_option,
                                      "proposal approve");
      if (approve_all_pending) {
        kc::vault::VaultWriter writer(project);
        const auto approved = writer.approve_pending(approval_preview_token);
        if (json_output) {
          auto ids = nlohmann::json::array();
          for (const auto& id : approved) ids.push_back(id.value);
          std::cout << nlohmann::json{{"ok", true}, {"command", "proposal approve"},
                                      {"result", {{"proposal_ids", ids}, {"status", "approved"}}}}.dump()
                    << '\n';
        } else if (!quiet) {
          std::cout << "Approved " << approved.size() << " proposal(s); the vault is unchanged\n"
                    << "Apply them: " << project_command(project) << " apply --all-approved\n";
        }
        return 0;
      }
      const kc::domain::ProposalId proposal_id{approve_proposal_id};
      kc::vault::VaultWriter writer(project);
      writer.approve(proposal_id, approval_preview_token, {.allow_overwrite_user_file = approval_overwrite});
      if (json_output) {
        std::cout << approval_success_json(proposal_id).dump() << '\n';
      } else if (!quiet) {
        std::cout << "Approved proposal " << proposal_id.value
                  << "; the vault is unchanged\n";
      }
      return 0;
    } catch (const kc::vault::VaultError& error) {
      const auto kind = error.kind();
      if (json_output) {
        std::cout << error_json("proposal approve", vault_error_code(kind),
                                error.what())
                         .dump()
                  << '\n';
      } else {
        std::cerr << "kc proposal approve: " << error.what() << '\n';
      }
      return vault_exit_code(kind);
    } catch (const std::exception& error) {
      if (json_output) {
        std::cout << error_json("proposal approve", "internal_error",
                                error.what())
                         .dump()
                  << '\n';
      } else {
        std::cerr << "kc proposal approve: unexpected error: " << error.what()
                  << '\n';
      }
      return 6;
    }
  }

  if (*reject_command) {
    try {
      discover_review_project_if_unspecified(project, *project_option,
                                             "proposal reject");
      const kc::domain::ProposalId proposal_id{reject_proposal_id};
      std::optional<std::string> reason;
      if (!rejection_reason.empty()) {
        reason = rejection_reason;
      }
      kc::review::ReviewService reviewer(project);
      reviewer.reject_proposal(proposal_id, reason);
      if (json_output) {
        std::cout << rejection_success_json(proposal_id, reason).dump() << '\n';
      } else if (!quiet) {
        std::cout << "Rejected proposal " << proposal_id.value
                  << "; the vault is unchanged\n";
      }
      return 0;
    } catch (const kc::review::ReviewError& error) {
      const auto kind = error.kind();
      if (json_output) {
        std::cout << error_json("proposal reject", review_error_code(kind),
                                error.what())
                         .dump()
                  << '\n';
      } else {
        std::cerr << "kc proposal reject: " << error.what() << '\n';
      }
      return review_exit_code(kind);
    } catch (const std::exception& error) {
      if (json_output) {
        std::cout << error_json("proposal reject", "internal_error",
                                error.what())
                         .dump()
                  << '\n';
      } else {
        std::cerr << "kc proposal reject: unexpected error: " << error.what()
                  << '\n';
      }
      return 6;
    }
  }

  if (*apply_command) {
    try {
      discover_project_if_unspecified(project, *project_option, "apply");
      kc::vault::VaultWriter writer(project);
      if (apply_all_approved) {
        const auto items = writer.apply_approved([&](const kc::vault::BatchApplyItem& item) {
          if (item.outcome == kc::vault::BatchApplyOutcome::failed ||
              item.outcome == kc::vault::BatchApplyOutcome::skipped) {
            std::cerr << "kc apply: " << item.proposal_id.value << ": " << item.error << '\n';
          } else if (!quiet && item.result) {
            std::cerr << "applied " << kc::domain::path_to_utf8(item.result->vault_path) << '\n';
          }
        });
        int exit_code = 0;
        for (const auto& item : items) {
          if (item.outcome == kc::vault::BatchApplyOutcome::failed && item.error_kind) {
            exit_code = vault_exit_code(*item.error_kind);
          }
        }
        const auto count = [&](const kc::vault::BatchApplyOutcome outcome) {
          return std::ranges::count(items, outcome, &kc::vault::BatchApplyItem::outcome);
        };
        if (json_output) {
          nlohmann::json output{{"ok", exit_code == 0}, {"command", "apply"},
                                {"result", {{"proposals", batch_apply_json(items)}}}};
          if (exit_code != 0) {
            output["error"] = {{"code", "batch_incomplete"},
                               {"message", "an apply failed; later proposals stay approved"}};
          }
          std::cout << output.dump() << '\n';
        } else if (!quiet) {
          if (items.empty()) std::cout << "No approved proposals.\n";
          else {
            std::cout << count(kc::vault::BatchApplyOutcome::applied) << " applied, "
                      << count(kc::vault::BatchApplyOutcome::failed) << " failed, "
                      << count(kc::vault::BatchApplyOutcome::skipped) << " skipped, "
                      << count(kc::vault::BatchApplyOutcome::not_attempted) << " not attempted\n";
          }
          if (exit_code != 0) {
            std::cout << "Each article is applied atomically on its own. Fix the failed one, "
                         "then rerun to apply the rest.\n";
          }
        }
        return exit_code;
      }
      const auto result = writer.apply(
          kc::domain::ProposalId{apply_proposal_id},
          {.allow_overwrite_user_file = allow_overwrite_user_file});
      if (json_output) {
        std::cout << apply_success_json(result).dump() << '\n';
      } else if (!quiet) {
        std::cout << "Applied proposal " << result.proposal_id.value << " to "
                  << kc::domain::path_to_utf8(result.vault_path) << '\n';
        if (result.backup_path) {
          std::cout << "Backed up the previous article at "
                    << result.backup_path->generic_string() << '\n';
        }
      }
      return 0;
    } catch (const kc::vault::VaultError& error) {
      const auto kind = error.kind();
      if (json_output) {
        std::cout << error_json("apply", vault_error_code(kind), error.what())
                         .dump()
                  << '\n';
      } else {
        std::cerr << "kc apply: " << error.what() << '\n';
      }
      return vault_exit_code(kind);
    } catch (const std::exception& error) {
      if (json_output) {
        std::cout << error_json("apply", "internal_error", error.what()).dump()
                  << '\n';
      } else {
        std::cerr << "kc apply: unexpected error: " << error.what() << '\n';
      }
      return 6;
    }
  }

  if (*search_command) {
    try {
      if (project_option->count() == 0U) {
        const auto discovered =
            find_project_root(std::filesystem::current_path());
        if (!discovered) {
          throw kc::search::SearchError(
              kc::search::SearchErrorKind::invalid_project,
              "no kc.json found in the current directory or its parents; "
              "run 'kc init' first");
        }
        project = *discovered;
      }

      kc::search::SearchIndex index(project);
      const auto results = index.search(search_query, search_limit);
      if (json_output) {
        std::cout << search_success_json(results).dump() << '\n';
      } else if (!quiet) {
        if (results.empty()) {
          std::cout << "No articles found.\n";
        }
        for (const auto& result : results) {
          std::cout << result.title << "\n  "
                    << kc::domain::path_to_utf8(result.vault_path) << '\n';
          if (!result.excerpt.empty()) {
            std::cout << "  " << result.excerpt << '\n';
          }
        }
      }
      return 0;
    } catch (const kc::search::SearchError& error) {
      const auto kind = error.kind();
      if (json_output) {
        std::cout << error_json("search", search_error_code(kind),
                                error.what())
                         .dump()
                  << '\n';
      } else {
        std::cerr << "kc search: " << error.what() << '\n';
      }
      return search_exit_code(kind);
    } catch (const std::exception& error) {
      if (json_output) {
        std::cout << error_json("search", "internal_error", error.what())
                         .dump()
                  << '\n';
      } else {
        std::cerr << "kc search: unexpected error: " << error.what() << '\n';
      }
      return 6;
    }
  }

  return 2;
}
