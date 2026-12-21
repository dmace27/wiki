#include "kc/review/review_service.hpp"

#include "kc/domain/path.hpp"
#include "kc/import/sha256.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <sstream>
#include <system_error>
#include <utility>

// Batch correction is a file-based front end to correct_page_text. It owns no
// state: the manifest binds each file to the exact draft that was exported.
namespace kc::review {
namespace {

constexpr std::string_view manifest_name = "manifest.json";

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
};

/// Load the exported pages, refusing a folder that belongs to another source
/// or to an older revision of this one.
std::vector<ManifestPage> read_manifest(const std::filesystem::path& directory,
                                        const ExtractionReview& review) {
  const auto content = read_file(directory / manifest_name);
  try {
    const auto manifest = nlohmann::json::parse(content);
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
    }
    return pages;
  } catch (const nlohmann::json::exception&) {
    throw ReviewError(ReviewErrorKind::invalid_input, "batch manifest is not valid");
  }
}

/// Remove a partial export. Only used on a directory this call found empty.
void discard_export(const std::filesystem::path& directory) noexcept {
  std::error_code ignored;
  std::filesystem::remove_all(directory, ignored);
}

}  // namespace

std::string_view to_string(const BatchPageOutcome value) {
  switch (value) {
    case BatchPageOutcome::corrected: return "corrected";
    case BatchPageOutcome::accepted: return "accepted";
    case BatchPageOutcome::already_reviewed: return "already_reviewed";
    case BatchPageOutcome::unedited: return "unedited";
    case BatchPageOutcome::failed: return "failed";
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
  return result;
}

std::vector<BatchPageResult> ReviewService::submit_exported_pages(
    const domain::SourceId& source_id, const std::filesystem::path& directory,
    const bool accept_unchanged) const {
  const auto review = review_extraction(source_id);
  std::vector<BatchPageResult> results;
  for (const auto& exported : read_manifest(directory, review)) {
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
      const bool unedited =
          file_hash == exported.draft_text_sha256 ||
          (draft_is_current && without_editor_changes(text) == without_editor_changes(current->text));

      // Check this before staleness: after a partial run, the stored text is
      // this file's text and no longer matches the exported draft hash.
      if (current->text_status == domain::TextStatus::reviewed && file_hash == current_hash) {
        result.outcome = BatchPageOutcome::already_reviewed;
      } else if (unedited && (!accept_unchanged || without_editor_changes(text).empty())) {
        // A blank draft is a failed page, so there is no text to accept.
        result.outcome = BatchPageOutcome::unedited;
      } else {
        // Accept the draft itself, not a copy with an editor's whitespace.
        if (unedited && draft_is_current) text = current->text;
        // The exported identity and hash are rechecked under the write lock, so
        // a stale draft cannot replace newer text.
        result.correction = correct_page_text(source_id, exported.page_number, std::move(text),
                                              exported.page_id, exported.draft_text_sha256);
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

}  // namespace kc::review
