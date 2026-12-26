#include "kc/import/integrity.hpp"
#include "methods.hpp"

#include "kc/domain/path.hpp"
#include "kc/domain/text.hpp"
#include "kc/review/review_service.hpp"
#include "kc/search/search_index.hpp"
#include "kc/vault/maintenance.hpp"
#include "kc/vault/preview.hpp"
#include "kc/vault/vault_writer.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <utility>

namespace kc::service {
namespace {

constexpr std::string_view article_changed =
    "This article changed since you read it. Read it again, then add it.";

std::optional<std::string> read_text(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return std::nullopt;
  std::string text{std::istreambuf_iterator<char>(input), {}};
  if (input.bad()) return std::nullopt;
  return text;
}

std::string file_in_the_way(const std::filesystem::path& path) {
  return "Your vault already has a file named " + domain::path_to_utf8(path.filename()) +
         ". Rename or move it, then add this article.";
}

/// Quotes grouped by the page they come from, in reading order.
Json sources_json(const review::ProposalReview& review) {
  std::map<std::tuple<std::string, std::uint32_t, std::string>, std::vector<std::string>> pages;
  for (const auto& evidence : review.citation_evidence) {
    auto& quotes = pages[{note_name(evidence.source_name), evidence.page_number, evidence.citation.page_id.value}];
    if (std::ranges::find(quotes, evidence.citation.quote) == quotes.end()) {
      quotes.push_back(evidence.citation.quote);
    }
  }
  auto sources = Json::array();
  for (const auto& [page, quotes] : pages) {
    sources.push_back({{"page_id", std::get<2>(page)},
                       {"note_name", std::get<0>(page)},
                       {"page_number", std::get<1>(page)},
                       {"quotes", quotes}});
  }
  return sources;
}

/// Every open proposal is listed, even a broken one: the user must be able to
/// see why it can't be added and discard it.
Json new_article_json(const Project& project, const review::ReviewService& service,
                      const review::ProposalSummary& summary, source_import::RetainedFiles& files) {
  const auto expected_path = project.vault() / domain::path_from_utf8(summary.title + ".md");
  Json article{{"proposal_id", summary.proposal_id.value},
               {"title", summary.title},
               {"is_update", summary.operation == domain::ProposalOperation::update_article},
               {"created_at", summary.created_at},
               {"valid", false},
               {"problems", Json::array()},
               {"file_in_the_way", false},
               {"path", domain::path_to_utf8(expected_path)},
               {"diff", ""},
               {"sources", Json::array()}};
  if (summary.article_id) article["article_id"] = summary.article_id->value;
  std::optional<vault::ArticlePreview> preview;
  try {
    const auto review = service.review_proposal(summary.proposal_id, {}, files);
    article["sources"] = sources_json(review);
    preview = review.preview;
  } catch (const std::exception& error) {
    article["problems"].push_back(explain_article_problem(error.what()));
    return article;
  }
  if (!preview->destination.empty()) {
    article["path"] = domain::path_to_utf8(project.root / preview->destination);
  }
  if (preview->after) article["markdown"] = *preview->after;
  if (preview->before && domain::is_valid_source_text(*preview->before)) article["before"] = *preview->before;
  article["diff"] = preview->diff;
  article["file_in_the_way"] = preview->untracked_collision;
  if (preview->valid) {
    article["valid"] = true;
    article["token"] = preview->token;
    return article;
  }
  std::vector<std::string> problems;
  if (preview->untracked_collision) problems.push_back(file_in_the_way(preview->destination));
  for (const auto& issue : preview->issues) {
    if (issue.path == "/destination") continue;  // The collision above.
    auto problem = explain_article_problem(issue.message);
    if (std::ranges::find(problems, problem) == problems.end()) problems.push_back(std::move(problem));
  }
  if (problems.empty()) problems.push_back(explain_article_problem(""));
  article["problems"] = problems;
  return article;
}

struct ProposalState {
  std::string status;
  std::string article_id;
  std::string approved_token;
};

std::optional<ProposalState> proposal_state(const Project& project, const std::string& proposal_id) {
  auto database = project.read_state();
  Statement row(database,
                "SELECT p.status, COALESCE(r.article_id, p.article_id), a.preview_sha256 FROM proposals p "
                "LEFT JOIN proposal_approvals a ON a.proposal_id = p.proposal_id "
                "LEFT JOIN apply_runs r ON r.proposal_id = p.proposal_id WHERE p.proposal_id = ?",
                {proposal_id});
  if (!row.next()) return std::nullopt;
  return ProposalState{row.text(0), row.text(1), row.text(2)};
}

/// Approve exactly what the user read, then write it. The approval stays when
/// writing fails, so adding again with the same token only repeats the write.
Json add_article(const Project& project, vault::VaultWriter& writer, const std::string& id,
                 const std::string& token) {
  const auto refused = [&](const std::string& message) {
    return Json{{"proposal_id", id}, {"added", false}, {"error", message}};
  };
  const auto state = proposal_state(project, id);
  if (!state) return refused("This article isn't waiting to be added anymore.");
  if (state->status == "applied") {
    // A repeated request, as after a double click. It is done already.
    if (!token.empty() && state->approved_token == token) {
      return {{"proposal_id", id}, {"added", true}, {"article_id", state->article_id}};
    }
    return refused("This article was already added.");
  }
  if (state->status != "pending" && state->status != "approved") {
    return refused("This article isn't waiting to be added anymore.");
  }
  const domain::ProposalId proposal{id};
  try {
    const auto preview = writer.preview(proposal);
    if (preview.untracked_collision) return refused(file_in_the_way(preview.destination));
    if (!preview.valid) {
      return refused(explain_article_problem(preview.issues.empty() ? "" : preview.issues.front().message));
    }
    if (token.empty() || preview.token != token) return refused(std::string(article_changed));
    if (state->status == "approved" && state->approved_token != token) {
      // Approved earlier, but the vault moved on and the user has now read the
      // current version. Replace the outdated approval.
      review::ReviewService(project.root).revoke_approval(proposal);
      writer.approve(proposal, token);
    } else if (state->status == "pending") {
      writer.approve(proposal, token);
    }
    const auto applied = writer.apply(proposal);
    return {{"proposal_id", id}, {"added", true}, {"article_id", applied.article_id.value}};
  } catch (const vault::VaultError& error) {
    if (error.kind() == vault::VaultErrorKind::validation_failed ||
        error.kind() == vault::VaultErrorKind::invalid_proposal_state) {
      return refused(std::string(article_changed));
    }
    return refused(translate(std::current_exception(), "The article couldn't be saved to the vault.").what());
  } catch (const std::exception&) {
    return refused(translate(std::current_exception(), "The article couldn't be saved to the vault.").what());
  }
}

/// Restore failures that depend on the version or the vault, not on the token.
ServiceError restore_failure(const vault::VaultError& error) {
  const std::string detail = error.what();
  if (error.kind() == vault::VaultErrorKind::proposal_not_found ||
      detail.find("invalid apply run ID") != std::string::npos) {
    return {Code::not_found, "That version isn't in the article's history anymore.", detail};
  }
  if (detail.find("legacy apply") != std::string::npos) {
    return {Code::invalid_input, "This version is too old to be brought back.", detail};
  }
  if (detail.find("current article encoding") != std::string::npos) {
    return {Code::conflict, "Move the unreadable article outside the vault to keep a backup, then select "
                            "this version again.", detail};
  }
  if (error.kind() == vault::VaultErrorKind::validation_failed) {
    return {Code::conflict, "This version can't be brought back, because its source files or the project "
                            "settings changed since.", detail};
  }
  return translate(std::current_exception(), "This version couldn't be brought back.");
}

std::string required_article(storage::Database& database, const std::string& article_id) {
  Statement row(database, "SELECT vault_path FROM articles WHERE article_id = ?", {article_id});
  if (!row.next()) throw ServiceError(Code::not_found, "This article isn't in the project anymore.");
  return row.text(0);
}

struct IssueText {
  std::string_view code;
  std::string_view message;
  std::string_view fix;
};

// Bringing a version back replaces the whole file, so say so wherever the
// user may have notes of their own in it. (The old file stays in the backups.)
constexpr std::string_view restore_fix =
    "Save your edits elsewhere, then restore a saved version from History. It replaces the whole file.";
constexpr std::string_view reindex_fix = "Click Rebuild search.";

constexpr std::array issue_texts{
    IssueText{"article_missing", "The file isn't in the vault anymore, or several files claim to be this article.",
              "Put the file back, or restore a saved version from History."},
    IssueText{"article_unsafe", "This isn't a normal file inside the vault, so the app leaves it alone.",
              "Replace it with the Markdown file itself."},
    IssueText{"article_unreadable", "The file can't be read as text.", "Save it again as UTF-8."},
    IssueText{"article_moved", "You moved this file, and search still has its old place.", reindex_fix},
    IssueText{"article_duplicate", "Another file is a copy of this article. Only the original gets updates.",
              "Delete the copy, or remove the article_id line at its top to keep it as your own note."},
    IssueText{"article_untracked", "This file looks like an article from the app, but isn't part of this project.",
              ""},
    IssueText{"frontmatter_changed", "The properties at the top were changed, so the app can't update it.",
              restore_fix},
    IssueText{"managed_section_changed",
              "You edited the part that the app writes, so the app can't update this article.",
              restore_fix},
    IssueText{"managed_markers_changed",
              "The hidden comments around the part that the app writes are gone or changed.", restore_fix},
    IssueText{"search_missing", "Search can't find this article.", reindex_fix},
    IssueText{"search_stale", "Search doesn't know your latest edits yet.", reindex_fix},
    IssueText{"source_copy_missing", "The notes this article links to are missing from the vault.",
              restore_fix},
    IssueText{"source_copy_changed", "The copy of your notes that this article links to was changed.",
              "Move the changed copy outside the vault, save your edits, then restore the current version from History."},
};

Json issue_json(const vault::VaultIssue& issue) {
  const auto found = std::ranges::find(issue_texts, issue.code, &IssueText::code);
  const bool known = found != issue_texts.end();
  return {{"severity", vault::to_string(issue.severity)},
          {"title", issue.title.empty() ? note_name(domain::path_to_utf8(issue.path.filename())) : issue.title},
          {"message", known ? found->message : "Something is wrong with this file."},
          {"fix", known ? found->fix : ""}};
}

}  // namespace

Json new_articles(const Request& request) {
  const auto project = request.project();
  const review::ReviewService service(project.root);
  auto summaries = service.list_proposals();
  std::erase_if(summaries, [](const auto& summary) {
    return summary.status != domain::ProposalStatus::pending &&
           summary.status != domain::ProposalStatus::approved;
  });
  // Oldest first, like the sidebar's list in `project.status`.
  std::ranges::reverse(summaries);
  auto articles = Json::array();
  source_import::RetainedFiles files;
  for (const auto& summary : summaries) articles.push_back(new_article_json(project, service, summary, files));
  return {{"articles", std::move(articles)}};
}

Json add_articles(const Request& request) {
  const auto project = request.project();
  const auto items = request.params.find("items");
  if (items == request.params.end() || !items->is_array() ||
      !std::ranges::all_of(*items, [](const Json& item) {
        return item.is_object() && item.contains("proposal_id") && item["proposal_id"].is_string() &&
               item.contains("token") && item["token"].is_string();
      })) {
    throw ServiceError(Code::invalid_input, "The app sent a request the engine doesn't understand.",
                       "items must be a list of {proposal_id, token}");
  }
  vault::VaultWriter writer(project.root);
  auto results = Json::array();
  for (const auto& item : *items) {
    results.push_back(
        add_article(project, writer, item["proposal_id"].get<std::string>(), item["token"].get<std::string>()));
  }
  return {{"results", std::move(results)}};
}

Json discard_article(const Request& request) {
  const auto project = request.project();
  const auto id = request.text("proposal_id");
  const auto state = proposal_state(project, id);
  if (!state) throw ServiceError(Code::not_found, "This article isn't waiting to be added anymore.");
  if (state->status == "applied") throw ServiceError(Code::changed, "This article was already added to the vault.");
  // Rejected or superseded already: what the user asked for is true.
  if (state->status == "pending" || state->status == "approved") {
    review::ReviewService(project.root).reject_proposal({id});
  }
  return Json::object();
}

Json read_article(const Request& request) {
  const auto project = request.project();
  const auto id = request.text("article_id");
  const auto path_now = [&] {
    auto database = project.read_state();
    return project.root / domain::path_from_utf8(required_article(database, id));
  };
  auto path = path_now();
  auto markdown = read_text(path);
  if (!markdown) {
    // Moving or renaming notes is normal in Obsidian. Reindexing finds the
    // file by the ID inside it and changes no file.
    static_cast<void>(vault::VaultMaintenance(project.root).reindex());
    path = path_now();
    markdown = read_text(path);
  }
  if (!markdown) {
    throw ServiceError(Code::not_found,
                       "This article's file isn't in the vault anymore. Bring it back from its history.");
  }
  if (!domain::is_valid_source_text(*markdown)) {
    throw ServiceError(Code::invalid_input, "This article isn't readable as UTF-8. Move it outside the vault "
                                           "to keep a backup, then restore a saved version from History.");
  }
  auto database = project.read_state();
  Statement row(database, "SELECT title, updated_at FROM articles WHERE article_id = ?", {id});
  if (!row.next()) throw ServiceError(Code::not_found, "This article isn't in the project anymore.");
  return {{"article_id", id}, {"title", row.text(0)}, {"path", domain::path_to_utf8(path)},
          {"markdown", *markdown}, {"updated_at", row.text(1)}};
}

Json search_articles(const Request& request) {
  const auto project = request.project();
  auto results = Json::array();
  try {
    const auto found = search::SearchIndex(project.root)
                           .search(request.text("query"), 20U, {.prefix_last_word = true, .plain_excerpt = true});
    for (const auto& hit : found) {
      results.push_back({{"article_id", hit.article_id.value}, {"title", hit.title}, {"excerpt", hit.excerpt}});
    }
  } catch (const search::SearchError& error) {
    // Only spaces or punctuation so far: nothing matches, and nothing is wrong.
    if (error.kind() != search::SearchErrorKind::invalid_query) throw;
  }
  return {{"results", std::move(results)}};
}

Json article_history(const Request& request) {
  const auto project = request.project();
  const auto id = request.text("article_id");
  {
    auto database = project.read_state();
    static_cast<void>(required_article(database, id));
  }
  const auto history = vault::VaultWriter(project.root).history(domain::ArticleId{id});
  auto revisions = Json::array();
  for (const auto& revision : history.at("revisions")) {
    // Oldest first in the library; the newest matters most to the reader.
    revisions.insert(revisions.begin(), Json{{"run_id", revision.at("apply_run_id")},
                                             {"applied_at", revision.at("applied_at")},
                                             {"current", revision.at("current")},
                                             {"restorable", revision.at("restorable")}});
  }
  return {{"revisions", std::move(revisions)}};
}

Json restore_preview(const Request& request) {
  const auto project = request.project();
  const domain::RunId run{request.text("run_id")};
  try {
    const auto preview = vault::VaultWriter(project.root).restore_preview(run);
    Json result{{"run_id", run.value},
                {"after", preview.at("after")},
                {"diff", preview.at("diff")},
                {"token", preview.at("preview_sha256")}};
    if (!preview.at("before").is_null()) result["before"] = preview.at("before");
    return result;
  } catch (const vault::VaultError& error) {
    throw restore_failure(error);
  }
}

Json restore_article(const Request& request) {
  const auto project = request.project();
  const domain::RunId run{request.text("run_id")};
  const auto token = request.text("token");
  vault::VaultWriter writer(project.root);
  try {
    if (writer.restore_preview(run).at("preview_sha256") != token) {
      throw ServiceError(Code::changed, "The article changed since you opened this version. Look at it again first.");
    }
    static_cast<void>(writer.restore(run, token));
  } catch (const vault::VaultError& error) {
    throw restore_failure(error);
  }
  return Json::object();
}

Json check_vault(const Request& request) {
  const auto project = request.project();
  const auto report = vault::VaultMaintenance(project.root).check();
  auto issues = Json::array();
  for (const auto& issue : report.issues) issues.push_back(issue_json(issue));
  return {{"articles_checked", report.articles_checked}, {"issues", std::move(issues)}};
}

Json reindex_vault(const Request& request) {
  const auto project = request.project();
  const auto result = vault::VaultMaintenance(project.root).reindex();
  return {{"reindexed", result.reindexed}, {"moved", result.moved.size()}, {"skipped", result.skipped.size()}};
}

}  // namespace kc::service
