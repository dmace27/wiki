#include "kc/review/review_service.hpp"

#include "kc/domain/path.hpp"
#include "kc/domain/text.hpp"
#include "kc/extraction/blank_page.hpp"
#include "kc/import/integrity.hpp"
#include "kc/import/sha256.hpp"
#include "kc/models/page_transcription.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <sstream>
#include <system_error>
#include <utility>

// Batch correction is a file-based front end to store_page_text. It owns no
// state: the manifest binds each file to the exact draft that was exported.
namespace kc::review {
namespace {

constexpr std::string_view manifest_name = "manifest.json";
constexpr std::string_view suggestion_extension = ".suggested.txt";

/// Derive file names from the page number only, so an edited manifest cannot
/// point a submission at files outside the exported directory.
std::string page_file_name(const std::uint32_t page_number, const std::string_view extension) {
  std::ostringstream name;
  name << "page-" << std::setw(4) << std::setfill('0') << page_number << extension;
  return name.str();
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  std::string content{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
  if (!input.is_open() || input.bad()) {
    throw ReviewError(ReviewErrorKind::invalid_input,
                      "could not read " + domain::path_to_utf8(path));
  }
  return content;
}

void write_file(const std::filesystem::path& path, const std::string_view content) {
  std::ofstream output(path, std::ios::binary);
  output.write(content.data(), static_cast<std::streamsize>(content.size()));
  output.close();
  if (!output) {
    throw ReviewError(ReviewErrorKind::invalid_input,
                      "could not write " + domain::path_to_utf8(path));
  }
}

/// Drop differences an editor makes by just saving a file: CRLF line endings
/// and whitespace at the end of the file.
std::string without_editor_changes(std::string text) {
  std::erase(text, '\r');
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
    text.pop_back();
  }
  return text;
}

struct ManifestPage {
  std::uint32_t page_number{1};
  domain::PageId page_id;
  std::string draft_text_sha256;
  /// Hash of the generated suggestion, if this page has one.
  std::optional<std::string> suggestion_sha256;
};

/// `pages` follows the order of `document["pages"]`, so one index fits both.
struct Manifest {
  nlohmann::json document;
  std::vector<ManifestPage> pages;
};

/// Replace the manifest in one step, so an interrupted run cannot leave a
/// partial file that makes the whole folder unusable.
void replace_manifest(const std::filesystem::path& directory, const nlohmann::json& document) {
  const auto temporary = directory / "manifest.json.tmp";
  write_file(temporary, document.dump(2) + "\n");
  std::error_code error;
  std::filesystem::rename(temporary, directory / manifest_name, error);
  if (error) {
    throw ReviewError(ReviewErrorKind::invalid_input,
                      "could not update batch manifest: " + error.message());
  }
}

/// Whether a file still holds the exported draft, ignoring editor-only changes.
bool is_unedited(const std::string& file_text, const ManifestPage& exported,
                 const std::string& current_text) {
  return source_import::sha256_text(file_text) == exported.draft_text_sha256 ||
         (source_import::sha256_text(current_text) == exported.draft_text_sha256 &&
          without_editor_changes(file_text) == without_editor_changes(current_text));
}

/// Load the exported pages, refusing a folder that belongs to another source
/// or to an older revision of this one.
Manifest read_manifest(const std::filesystem::path& directory, const ExtractionReview& review) {
  const auto content = read_file(directory / manifest_name);
  try {
    auto manifest = nlohmann::json::parse(content);
    if (manifest.at("schema_version").get<int>() != 1) {
      throw ReviewError(ReviewErrorKind::invalid_input, "unsupported batch manifest version");
    }
    if (manifest.at("source_id").get<std::string>() != review.source_id.value) {
      throw ReviewError(ReviewErrorKind::invalid_input,
                        "folder was exported from another source: " +
                            manifest.at("source_id").get<std::string>());
    }
    if (manifest.at("source_version_id").get<std::string>() != review.source_version_id.value) {
      throw ReviewError(ReviewErrorKind::invalid_state,
                        "source has a newer revision than this folder; export it again");
    }
    std::vector<ManifestPage> pages;
    for (const auto& page : manifest.at("pages")) {
      pages.push_back({.page_number = page.at("page_number").get<std::uint32_t>(),
                       .page_id = {page.at("page_id").get<std::string>()},
                       .draft_text_sha256 = page.at("draft_text_sha256").get<std::string>()});
      if (page.contains("suggestion")) {
        pages.back().suggestion_sha256 =
            page.at("suggestion").at("text_sha256").get<std::string>();
      }
    }
    return {.document = std::move(manifest), .pages = std::move(pages)};
  } catch (const nlohmann::json::exception&) {
    throw ReviewError(ReviewErrorKind::invalid_input, "batch manifest is not valid");
  }
}

/// Where the latest export folder of a source is recorded. It lives in the
/// cache because it is only a convenience: losing it loses nothing but a hint.
std::filesystem::path export_record_path(const std::filesystem::path& project_root,
                                         const domain::ProjectConfig& config,
                                         const domain::SourceId& source_id) {
  return project_root / config.paths.cache / "review-exports" / (source_id.value + ".json");
}

/// Record a finished export folder. A failure here must not fail the export,
/// whose files are already complete, so it is ignored.
void record_export_folder(const std::filesystem::path& record,
                          const BatchExportResult& result) noexcept {
  try {
    std::error_code error;
    std::filesystem::create_directories(record.parent_path(), error);
    if (error) return;
    const auto temporary = std::filesystem::path(record).concat(".tmp");
    write_file(temporary, nlohmann::json{{"schema_version", 1},
                                         {"source_version_id", result.source_version_id.value},
                                         {"directory", domain::path_to_utf8(result.directory)}}
                              .dump(2) + "\n");
    std::filesystem::rename(temporary, record, error);
  } catch (...) {
    // Only `kc status` hints depend on this record.
  }
}

/// Remove a partial export. Only used on a directory this call found empty.
void discard_export(const std::filesystem::path& directory) noexcept {
  std::error_code ignored;
  std::filesystem::remove_all(directory, ignored);
}

}  // namespace

std::optional<ExportFolder> read_export_folder(const std::filesystem::path& directory) {
  try {
    std::error_code error;
    if (!std::filesystem::is_regular_file(directory / manifest_name, error)) return std::nullopt;
    const auto manifest = nlohmann::json::parse(read_file(directory / manifest_name));
    if (manifest.at("schema_version").get<int>() != 1) return std::nullopt;
    ExportFolder folder{
        .directory = directory,
        .source_id = {manifest.at("source_id").get<std::string>()},
        .source_version_id = {manifest.at("source_version_id").get<std::string>()},
        .pages = {}};
    for (const auto& page : manifest.at("pages")) {
      const auto page_number = page.at("page_number").get<std::uint32_t>();
      auto suggestion_path = directory / page_file_name(page_number, suggestion_extension);
      const bool has_suggestion = page.contains("suggestion") &&
                                  std::filesystem::is_regular_file(suggestion_path, error);
      folder.pages.push_back(
          {.page_number = page_number,
           .page_id = {page.at("page_id").get<std::string>()},
           .has_suggestion = has_suggestion,
           .draft_text_sha256 = page.at("draft_text_sha256").get<std::string>(),
           .text_path = directory / page_file_name(page_number, ".txt"),
           .suggestion_path = std::move(suggestion_path)});
    }
    return folder;
  } catch (const nlohmann::json::exception&) {
    return std::nullopt;
  } catch (const ReviewError&) {
    return std::nullopt;
  }
}

std::size_t copy_matching_suggestions(const std::filesystem::path& from,
                                      const std::filesystem::path& to) {
  const auto source = read_export_folder(from);
  const auto target = read_export_folder(to);
  if (!source || !target) return 0;
  try {
    const auto source_manifest = nlohmann::json::parse(read_file(from / manifest_name));
    auto target_manifest = nlohmann::json::parse(read_file(to / manifest_name));
    std::size_t copied = 0;
    for (std::size_t index = 0; index < target->pages.size(); ++index) {
      const auto& page = target->pages[index];
      const auto match = std::ranges::find_if(source->pages, [&](const ExportFolderPage& other) {
        return other.has_suggestion && other.page_id == page.page_id &&
               other.draft_text_sha256 == page.draft_text_sha256;
      });
      if (page.has_suggestion || match == source->pages.end()) continue;
      const auto position = static_cast<std::size_t>(match - source->pages.begin());
      const auto& recorded = source_manifest.at("pages").at(position).at("suggestion");
      const auto text = read_file(match->suggestion_path);
      if (source_import::sha256_text(text) != recorded.at("text_sha256").get<std::string>()) {
        continue;
      }
      write_file(page.suggestion_path, text);
      target_manifest.at("pages").at(index)["suggestion"] = recorded;
      ++copied;
    }
    // Files first, manifest last: a file without its entry is generated again.
    if (copied != 0U) replace_manifest(to, target_manifest);
    return copied;
  } catch (const nlohmann::json::exception&) {
    return 0;
  }
}

std::optional<ExportFolder> find_export_folder(const std::filesystem::path& project_root,
                                               const domain::ProjectConfig& config,
                                               const domain::SourceId& source_id) {
  try {
    const auto record_path = export_record_path(project_root, config, source_id);
    std::error_code error;
    if (!std::filesystem::is_regular_file(record_path, error)) return std::nullopt;
    const auto record = nlohmann::json::parse(read_file(record_path));
    // Trust the manifest over the record: the folder is what a submit reads.
    auto folder =
        read_export_folder(domain::path_from_utf8(record.at("directory").get<std::string>()));
    if (!folder || folder->source_id != source_id ||
        folder->source_version_id.value != record.at("source_version_id").get<std::string>()) {
      return std::nullopt;
    }
    return folder;
  } catch (const nlohmann::json::exception&) {
    return std::nullopt;
  } catch (const ReviewError&) {
    return std::nullopt;
  }
}

std::string_view to_string(const BatchPageOutcome value) {
  switch (value) {
    case BatchPageOutcome::corrected: return "corrected";
    case BatchPageOutcome::accepted: return "accepted";
    case BatchPageOutcome::suggestion_accepted: return "suggestion_accepted";
    case BatchPageOutcome::already_reviewed: return "already_reviewed";
    case BatchPageOutcome::unedited: return "unedited";
    case BatchPageOutcome::failed: return "failed";
  }
  return "failed";
}

std::string_view to_string(const SuggestionOutcome value) {
  switch (value) {
    case SuggestionOutcome::suggested: return "suggested";
    case SuggestionOutcome::already_suggested: return "already_suggested";
    case SuggestionOutcome::not_needed: return "not_needed";
    case SuggestionOutcome::blank: return "blank";
    case SuggestionOutcome::not_attempted: return "not_attempted";
    case SuggestionOutcome::failed: return "failed";
  }
  return "failed";
}

BatchExportResult ReviewService::export_pending_pages(
    const domain::SourceId& source_id, const std::filesystem::path& directory) const {
  const auto review = review_extraction(source_id);
  BatchExportResult result{.source_id = review.source_id,
                           .source_version_id = review.source_version_id,
                           .directory = std::filesystem::absolute(directory).lexically_normal()};
  std::vector<ExtractionReviewPage> pending;
  // Failed pages have no usable text yet, so they need a reviewer as well.
  std::ranges::copy_if(review.pages, std::back_inserter(pending), [](const auto& page) {
    return page.text_status == domain::TextStatus::failed ||
           domain::needs_extraction_review(page.text_status, page.require_review);
  });
  if (pending.empty()) return result;

  // Never write into a folder with content: it may hold unsubmitted edits.
  std::error_code error;
  if (std::filesystem::exists(result.directory) &&
      (!std::filesystem::is_directory(result.directory) ||
       !std::filesystem::is_empty(result.directory, error) || error)) {
    throw ReviewError(ReviewErrorKind::invalid_input,
                      "export folder must be new or empty so unsubmitted edits are kept: " +
                          domain::path_to_utf8(result.directory));
  }
  std::filesystem::create_directories(result.directory, error);
  if (error) {
    throw ReviewError(ReviewErrorKind::invalid_input,
                      "could not create export folder: " + error.message());
  }

  try {
    auto manifest_pages = nlohmann::json::array();
    for (const auto& page : pending) {
      ExportedPage exported{
          .page_number = page.page_number,
          .text_path = result.directory / page_file_name(page.page_number, ".txt")};
      write_file(exported.text_path, page.text);
      if (page.image_path) {
        exported.image_path = result.directory / page_file_name(page.page_number, ".png");
        std::filesystem::copy_file(project_root_ / *page.image_path, *exported.image_path);
      }
      manifest_pages.push_back({{"page_number", page.page_number},
                                {"page_id", page.page_id.value},
                                {"draft_text_sha256", source_import::sha256_text(page.text)}});
      result.pages.push_back(std::move(exported));
    }
    // Write the manifest last: a folder without one is incomplete and cannot
    // be submitted.
    write_file(result.directory / manifest_name,
               nlohmann::json{{"schema_version", 1},
                              {"source_id", review.source_id.value},
                              {"source_version_id", review.source_version_id.value},
                              {"pages", std::move(manifest_pages)}}
                       .dump(2) + "\n");
  } catch (const std::filesystem::filesystem_error& failure) {
    discard_export(result.directory);
    throw ReviewError(ReviewErrorKind::invalid_input,
                      "could not export page image: " + failure.code().message());
  } catch (...) {
    discard_export(result.directory);
    throw;
  }
  record_export_folder(export_record_path(project_root_, config_, result.source_id), result);
  return result;
}

std::vector<BatchPageResult> ReviewService::submit_exported_pages(
    const domain::SourceId& source_id, const std::filesystem::path& directory,
    const bool accept_unchanged, const std::vector<std::uint32_t>& accept_suggestions) const {
  source_import::RetainedFiles files;
  const auto review = review_extraction(source_id, files);
  const auto manifest = read_manifest(directory, review);
  // Check the whole list before submitting anything, so a mistyped page number
  // cannot leave the command half done.
  for (const auto page_number : accept_suggestions) {
    const auto exported = std::ranges::find(manifest.pages, page_number, &ManifestPage::page_number);
    if (exported == manifest.pages.end() || !exported->suggestion_sha256) {
      throw ReviewError(ReviewErrorKind::invalid_input,
                        "folder has no suggestion for page " + std::to_string(page_number));
    }
  }
  std::vector<BatchPageResult> results;
  for (const auto& exported : manifest.pages) {
    BatchPageResult result{.page_number = exported.page_number};
    try {
      auto text = read_file(directory / page_file_name(exported.page_number, ".txt"));
      const auto current = std::ranges::find(review.pages, exported.page_number,
                                             &ExtractionReviewPage::page_number);
      if (current == review.pages.end()) {
        throw ReviewError(ReviewErrorKind::page_not_found, "source has no such extracted page");
      }
      const auto current_hash = source_import::sha256_text(current->text);
      const auto file_hash = source_import::sha256_text(text);
      const bool draft_is_current = current_hash == exported.draft_text_sha256;
      const bool unedited = is_unedited(text, exported, current->text);
      const bool use_suggestion =
          std::ranges::find(accept_suggestions, exported.page_number) != accept_suggestions.end();

      // Check this before staleness: after a partial run, the stored text is
      // this file's text (or its suggestion) and no longer matches the
      // exported draft hash.
      if (current->text_status == domain::TextStatus::reviewed &&
          (file_hash == current_hash || (unedited && exported.suggestion_sha256 == current_hash))) {
        result.outcome = BatchPageOutcome::already_reviewed;
      } else if (current->text_status == domain::TextStatus::reviewed ||
                 current->text_status == domain::TextStatus::blank) {
        throw ReviewError(ReviewErrorKind::invalid_state,
                          "page was already checked with different text; inspect it again");
      } else if (use_suggestion) {
        // Two candidate texts and one page: let the reviewer pick, never guess.
        if (!unedited) {
          throw ReviewError(ReviewErrorKind::invalid_input,
                            "page has both your edits and an accepted suggestion; submit it "
                            "without --accept-suggestions to use your edits");
        }
        auto suggestion =
            read_file(directory / page_file_name(exported.page_number, suggestion_extension));
        // Only the generated text can be accepted this way. A changed file may
        // be a half-finished edit, which belongs in the draft file instead.
        if (source_import::sha256_text(suggestion) != *exported.suggestion_sha256) {
          throw ReviewError(ReviewErrorKind::invalid_state,
                            "suggestion file changed after it was generated; copy the text you "
                            "want into " + page_file_name(exported.page_number, ".txt"));
        }
        if (!has_readable_text(suggestion)) {
          throw ReviewError(ReviewErrorKind::invalid_input,
                            "the model could not read this page, so its suggestion has no text to "
                            "accept; if the page has writing, type it into " +
                                page_file_name(exported.page_number, ".txt"));
        }
        result.correction = store_page_text(source_id, exported.page_number, suggestion,
                                            domain::TextStatus::reviewed, exported.page_id,
                                            exported.draft_text_sha256, files, true);
        result.outcome = BatchPageOutcome::suggestion_accepted;
      } else if (unedited && (!accept_unchanged || without_editor_changes(text).empty())) {
        // A blank draft is a failed page, so there is no text to accept.
        result.outcome = BatchPageOutcome::unedited;
      } else {
        // Accept the draft itself, not a copy with an editor's whitespace.
        if (unedited && draft_is_current) text = current->text;
        // The exported identity and hash are rechecked under the write lock, so
        // a stale draft cannot replace newer text.
        result.correction = store_page_text(source_id, exported.page_number, text,
                                            domain::TextStatus::reviewed, exported.page_id,
                                            exported.draft_text_sha256, files, true);
        result.outcome = unedited ? BatchPageOutcome::accepted : BatchPageOutcome::corrected;
      }
    } catch (const ReviewError& error) {
      // Record the failure and continue: earlier pages are already committed,
      // and later pages do not depend on this one.
      result.outcome = BatchPageOutcome::failed;
      result.failure = BatchPageFailure{error.kind(), error.what()};
    }
    results.push_back(std::move(result));
  }
  return results;
}

const domain::OllamaConfig& ReviewService::ollama_config() const noexcept {
  return config_.providers.llm.ollama;
}

std::vector<PageSuggestionResult> ReviewService::suggest_exported_pages(
    const domain::SourceId& source_id, const std::filesystem::path& directory,
    models::LanguageModel& model,
    const std::function<void(const PageSuggestionResult&)>& on_page) const {
  // One slow page may time out, but two model failures in a row mean the model
  // is missing or down, and every remaining page would fail the same way.
  constexpr int maximum_consecutive_model_failures = 2;
  int consecutive_model_failures = 0;
  const auto review = review_extraction(source_id);
  auto manifest = read_manifest(directory, review);
  std::vector<PageSuggestionResult> results;
  std::vector<SuggestionReviewPage> review_pages;
  for (std::size_t index = 0; index < manifest.pages.size(); ++index) {
    const auto& exported = manifest.pages[index];
    const auto path = directory / page_file_name(exported.page_number, suggestion_extension);
    PageSuggestionResult result{.page_number = exported.page_number};
    // Flags are derived from the two texts, so they are computed on every run
    // and never stored where they could go stale.
    const auto add_to_review = [&](const std::string& draft, const std::string& suggestion) {
      result.text_path = path;
      auto check = check_suggestion(draft, suggestion);
      result.flags = std::move(check.flags);
      result.unchecked = std::move(check.unchecked);
      review_pages.push_back({.page_number = exported.page_number,
                              .image_file = page_file_name(exported.page_number, ".png"),
                              .suggestion = suggestion,
                              .draft_is_blank = without_editor_changes(draft).empty(),
                              .flags = result.flags,
                              .unchecked = result.unchecked});
    };
    try {
      const auto page = std::ranges::find(review.pages, exported.page_number,
                                          &ExtractionReviewPage::page_number);
      if (page == review.pages.end()) {
        throw ReviewError(ReviewErrorKind::page_not_found, "source has no such extracted page");
      }
      const bool checked = page->text_status == domain::TextStatus::reviewed ||
                           page->text_status == domain::TextStatus::blank;
      const auto draft = checked ? std::string{} :
          read_file(directory / page_file_name(exported.page_number, ".txt"));
      if (checked || !is_unedited(draft, exported, page->text)) {
        result.outcome = SuggestionOutcome::not_needed;
      } else if (exported.suggestion_sha256 && std::filesystem::exists(path)) {
        // Keep it even if its text changed: the reviewer may be working in it.
        add_to_review(draft, read_file(path));
        result.outcome = SuggestionOutcome::already_suggested;
      } else if (page->page_id != exported.page_id ||
                 source_import::sha256_text(page->text) != exported.draft_text_sha256) {
        // The suggestion could never be accepted, so do not spend time on it.
        throw ReviewError(ReviewErrorKind::invalid_state, "page changed after export; export it again");
      } else if (!page->image_path) {
        // Without an image a model invents a page instead of reading one.
        throw ReviewError(ReviewErrorKind::invalid_state, "page has no image to transcribe");
      } else if (without_editor_changes(page->text).empty() &&
                 extraction::is_blank_page(project_root_ / *page->image_path)) {
        // Extracted before blank pages had their own status. Asked about one,
        // the model answers "[illegible]" instead of nothing.
        result.outcome = SuggestionOutcome::blank;
      } else if (!still_pending(source_id, *page)) {
        // Reviewing another page may have taken minutes. The initial
        // snapshot no longer tells us whether this request is needed.
        result.outcome = SuggestionOutcome::not_needed;
      } else if (consecutive_model_failures >= maximum_consecutive_model_failures) {
        result.outcome = SuggestionOutcome::not_attempted;
      } else {
        const auto text =
            models::transcribe_page(model, read_file(project_root_ / *page->image_path), page->text);
        consecutive_model_failures = 0;
        if (!domain::is_valid_source_text(text)) {
          throw ReviewError(ReviewErrorKind::invalid_input, "model returned text that is not valid UTF-8");
        }
        // Record the hash only after the file is complete. If the run stops in
        // between, the page has no recorded suggestion and is generated again.
        write_file(path, text);
        manifest.document["pages"][index]["suggestion"] = {
            {"model", model.model_name()},
            {"prompt_version", models::page_transcription_prompt_version},
            {"text_sha256", source_import::sha256_text(text)}};
        replace_manifest(directory, manifest.document);
        add_to_review(draft, text);
        result.outcome = SuggestionOutcome::suggested;
      }
    } catch (const models::ModelAdapterError& error) {
      ++consecutive_model_failures;
      result.error = error.what();
    } catch (const ReviewError& error) {
      // Continue: pages are independent, and earlier suggestions are saved.
      result.error = error.what();
    }
    if (on_page) on_page(result);
    results.push_back(std::move(result));
  }
  const auto review_path = directory / suggestion_review_name;
  if (review_pages.empty()) {
    // Nothing is left to check; do not leave a list of finished pages behind.
    std::error_code ignored;
    std::filesystem::remove(review_path, ignored);
  } else {
    write_file(review_path, render_suggestion_review(review_pages));
  }
  return results;
}

}  // namespace kc::review
