#include "kc/status/project_status.hpp"

#include "project_state.hpp"

#include "kc/domain/path.hpp"
#include "kc/review/review_service.hpp"
#include "kc/storage/database.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <set>
#include <string>
#include <string_view>

namespace kc::status {
namespace {

using detail::Statement;

domain::SourceKind parse_source_kind(const std::string_view value) {
  if (value == "pdf") return domain::SourceKind::pdf;
  if (value == "markdown") return domain::SourceKind::markdown;
  if (value == "text") return domain::SourceKind::text;
  throw StatusError(StatusErrorKind::state_error,
                    "unknown source kind in state: " + std::string(value));
}

domain::TextStatus parse_text_status(const std::string_view value) {
  if (value == "native") return domain::TextStatus::native;
  if (value == "ocr_unreviewed") return domain::TextStatus::ocr_unreviewed;
  if (value == "reviewed") return domain::TextStatus::reviewed;
  if (value == "failed") return domain::TextStatus::failed;
  if (value == "blank") return domain::TextStatus::blank;
  throw StatusError(StatusErrorKind::state_error,
                    "unknown page text status in state: " + std::string(value));
}

domain::ProposalStatus parse_proposal_status(const std::string_view value) {
  if (value == "pending") return domain::ProposalStatus::pending;
  if (value == "approved") return domain::ProposalStatus::approved;
  if (value == "rejected") return domain::ProposalStatus::rejected;
  if (value == "applied") return domain::ProposalStatus::applied;
  if (value == "superseded") return domain::ProposalStatus::superseded;
  throw StatusError(StatusErrorKind::state_error,
                    "unknown proposal status in state: " + std::string(value));
}

/// Find the last exported review folder and count the pages in it that still
/// need review. `unreviewed` holds the IDs of every current page an export
/// would include, so pages submitted or re-extracted since do not count.
std::optional<ReviewFolder> inspect_review_folder(const detail::LoadedProject& project,
                                                  const SourceSummary& source,
                                                  const std::set<std::string>& unreviewed) {
  if (unreviewed.empty()) return std::nullopt;
  const auto folder = review::find_export_folder(project.root, project.config, source.source_id);
  if (!folder || folder->source_version_id != source.latest_version_id) return std::nullopt;
  ReviewFolder result{.directory = folder->directory};
  for (const auto& page : folder->pages) {
    if (!unreviewed.contains(page.page_id.value)) continue;
    ++result.pending_pages;
    if (!page.has_suggestion) ++result.pages_without_suggestion;
  }
  if (result.pending_pages == 0U) return std::nullopt;
  return result;
}

/// Count the current pages of one version. Review uses the same rule as
/// compile, so "ready" here means exactly "compile may cite this page".
void count_pages(sqlite3* connection, const detail::LoadedProject& project,
                 SourceSummary& source) {
  Statement pages(connection,
                  "SELECT text_status, require_review, page_id FROM source_pages "
                  "WHERE source_version_id = ?1 AND is_current = 1");
  pages.bind_text(1, source.latest_version_id.value);
  // Pages a batch export includes: failed ones and those waiting for review.
  std::set<std::string> unreviewed;
  while (pages.next()) {
    ++source.page_count;
    const auto text_status = parse_text_status(pages.text(0));
    if (text_status == domain::TextStatus::failed) {
      ++source.failed_pages;
      unreviewed.insert(pages.text(2));
    } else if (text_status == domain::TextStatus::blank) {
      ++source.blank_pages;
    } else if (domain::needs_extraction_review(text_status, pages.integer(1) != 0)) {
      ++source.pending_review_pages;
      unreviewed.insert(pages.text(2));
    } else {
      ++source.ready_pages;
    }
  }
  source.review_folder = inspect_review_folder(project, source, unreviewed);

  Statement run(connection,
                "SELECT status FROM extraction_runs WHERE source_version_id = ?1 "
                "ORDER BY rowid DESC LIMIT 1");
  run.bind_text(1, source.latest_version_id.value);
  if (run.next()) {
    source.extraction_status = run.text(0);
  }
}

std::vector<SourceSummary> read_sources(sqlite3* connection,
                                        const detail::LoadedProject& project) {
  // Only the latest version (highest rowid, the selector import, extract and
  // compile all use) counts; earlier versions are retained history.
  Statement statement(
      connection,
      "SELECT s.source_id, s.display_name, s.source_kind, s.handwritten, "
      "v.source_version_id, v.original_filename, "
      "(SELECT COUNT(*) FROM source_versions c WHERE c.source_id = s.source_id) "
      "FROM sources s JOIN source_versions v ON v.source_id = s.source_id "
      "WHERE s.archived_at IS NULL AND v.rowid = "
      "(SELECT MAX(v2.rowid) FROM source_versions v2 WHERE v2.source_id = s.source_id) "
      "ORDER BY s.created_at, s.rowid");
  std::vector<SourceSummary> sources;
  while (statement.next()) {
    SourceSummary source{
        .source_id = domain::SourceId{statement.text(0)},
        .display_name = statement.text(1),
        .source_kind = parse_source_kind(statement.text(2)),
        .handwritten = statement.integer(3) != 0,
        .latest_version_id = domain::SourceVersionId{statement.text(4)},
        .original_filename = statement.text(5),
        .version_count = static_cast<std::size_t>(statement.integer(6))};
    sources.push_back(std::move(source));
  }
  for (auto& source : sources) {
    count_pages(connection, project, source);
  }
  return sources;
}

ProposalCounts read_proposal_counts(sqlite3* connection) {
  Statement statement(connection, "SELECT status, COUNT(*) FROM proposals GROUP BY status");
  ProposalCounts counts;
  while (statement.next()) {
    const auto count = static_cast<std::size_t>(statement.integer(1));
    switch (parse_proposal_status(statement.text(0))) {
      case domain::ProposalStatus::pending: counts.pending = count; break;
      case domain::ProposalStatus::approved: counts.approved = count; break;
      case domain::ProposalStatus::rejected: counts.rejected = count; break;
      case domain::ProposalStatus::applied: counts.applied = count; break;
      case domain::ProposalStatus::superseded: counts.superseded = count; break;
    }
  }
  return counts;
}

std::vector<OpenProposal> read_open_proposals(sqlite3* connection) {
  Statement statement(connection,
                      "SELECT proposal_id, status, operation, payload_json, created_at "
                      "FROM proposals WHERE status IN ('pending', 'approved') "
                      "ORDER BY created_at, rowid");
  std::vector<OpenProposal> proposals;
  while (statement.next()) {
    OpenProposal proposal{
        .proposal_id = domain::ProposalId{statement.text(0)},
        .status = parse_proposal_status(statement.text(1)),
        .operation = statement.text(2) == "update_article"
                         ? domain::ProposalOperation::update_article
                         : domain::ProposalOperation::create_article,
        .title = {},
        .created_at = statement.text(4)};
    // The title is only for display; a payload that does not parse still
    // lists the proposal so it can be inspected with `kc proposal show`.
    const auto payload = nlohmann::json::parse(statement.text(3), nullptr, false);
    if (!payload.is_discarded()) {
      const auto title = payload.value(nlohmann::json::json_pointer("/article/title"),
                                       nlohmann::json());
      if (title.is_string()) proposal.title = title.get<std::string>();
    }
    proposals.push_back(std::move(proposal));
  }
  return proposals;
}

std::vector<ArticleSummary> read_articles(sqlite3* connection) {
  Statement statement(connection,
                      "SELECT article_id, title, vault_path, updated_at FROM articles "
                      "ORDER BY title COLLATE NOCASE, article_id");
  std::vector<ArticleSummary> articles;
  while (statement.next()) {
    articles.push_back({.article_id = domain::ArticleId{statement.text(0)},
                        .title = statement.text(1),
                        .vault_path = statement.text(2),
                        .updated_at = statement.text(3)});
  }
  return articles;
}

/// Quote an argument for a POSIX shell (PowerShell on Windows), the same way
/// the CLI quotes the other commands it prints.
std::string shell_argument(const std::string_view value) {
  std::string result{"'"};
  for (const auto character : value) {
    if (character == '\'') {
#if defined(_WIN32)
      result += "''";
#else
      result += "'\\''";
#endif
    } else {
      result.push_back(character);
    }
  }
  return result + "'";
}

}  // namespace

std::optional<std::string> next_command(const SourceSummary& source) {
  const auto& id = source.source_id.value;
  if (!source.extraction_status || source.page_count == 0U) {
    return "kc extract " + id;
  }
  if (const auto& folder = source.review_folder) {
    // Exporting again would be refused: the folder may hold unsubmitted edits.
    const auto directory = shell_argument(domain::path_to_utf8(folder->directory));
    if (source.handwritten && folder->pages_without_suggestion != 0U) {
      return "kc review extraction " + id + " --suggest-dir " + directory;
    }
    return "kc review extraction " + id + " --submit-dir " + directory;
  }
  if (source.pending_review_pages + source.failed_pages != 0U) {
    return "kc review extraction " + id + " --export-dir DIR";
  }
  if (source.ready_pages != 0U) {
    return "kc compile --concept \"TOPIC\" --source " + id;
  }
  return std::nullopt;
}

ProjectStatus read_project_status(const std::filesystem::path& project_root) {
  const auto project = detail::load_project(project_root);
  auto database = detail::open_state_read_only(project);
  auto* connection = database.native_handle();
  try {
    // One read transaction gives every count the same snapshot, even if a
    // concurrent command commits halfway through.
    database.execute("BEGIN");
    ProjectStatus status{.project_root = project.root,
                         .vault_path = project.config.paths.vault,
                         .sources = read_sources(connection, project),
                         .proposals = read_proposal_counts(connection),
                         .open_proposals = read_open_proposals(connection),
                         .articles = read_articles(connection),
                         .recovery = detail::inspect_recovery_work(project, database)};
    database.execute("COMMIT");
    return status;
  } catch (const storage::StorageError& error) {
    throw StatusError(StatusErrorKind::state_error, error.what());
  }
}

}  // namespace kc::status
