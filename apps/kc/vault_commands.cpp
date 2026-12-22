#include "vault_commands.hpp"

#include "kc/domain/path.hpp"
#include "kc/vault/maintenance.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace kc::cli {
namespace {

using kc::domain::path_to_utf8;

nlohmann::json issue_json(const kc::vault::VaultIssue& issue) {
  return {{"code", issue.code},
          {"severity", kc::vault::to_string(issue.severity)},
          {"article_id", issue.article_id ? nlohmann::json(issue.article_id->value) : nlohmann::json(nullptr)},
          {"title", issue.title.empty() ? nlohmann::json(nullptr) : nlohmann::json(issue.title)},
          {"path", issue.path.empty() ? nlohmann::json(nullptr) : nlohmann::json(path_to_utf8(issue.path))},
          {"message", issue.message},
          {"fix", issue.fix.empty() ? nlohmann::json(nullptr) : nlohmann::json(issue.fix)}};
}

nlohmann::json issues_json(const std::vector<kc::vault::VaultIssue>& issues) {
  auto array = nlohmann::json::array();
  for (const auto& issue : issues) array.push_back(issue_json(issue));
  return array;
}

std::string megabytes(const std::uintmax_t bytes) {
  std::ostringstream output;
  output << std::fixed << std::setprecision(1) << static_cast<double>(bytes) / 1'000'000.0 << " MB";
  return output.str();
}

std::string plural(const std::size_t count, const std::string& word) {
  return std::to_string(count) + " " + word + (count == 1U ? "" : "s");
}

void print_issue(const kc::vault::VaultIssue& issue) {
  std::cout << kc::vault::to_string(issue.severity) << "  " << issue.code;
  if (!issue.path.empty()) std::cout << "  " << path_to_utf8(issue.path);
  std::cout << "\n  " << issue.message << '\n';
  if (!issue.fix.empty()) std::cout << "  fix: " << issue.fix << '\n';
}

}  // namespace

int run_vault_check(const std::filesystem::path& project, const bool json_output, const bool quiet) {
  const auto report = kc::vault::VaultMaintenance(project).check();
  const auto errors = report.count(kc::vault::IssueSeverity::error);
  if (json_output) {
    auto unlinked = nlohmann::json::array();
    for (const auto& path : report.source_copies.unlinked) unlinked.push_back(path_to_utf8(path));
    nlohmann::json output{
        {"ok", report.ok()},
        {"command", "vault check"},
        {"result",
         {{"articles_checked", report.articles_checked},
          {"errors", errors},
          {"warnings", report.count(kc::vault::IssueSeverity::warning)},
          {"issues", issues_json(report.issues)},
          {"source_copies",
           {{"directory", path_to_utf8(report.source_copies.directory)},
            {"files", report.source_copies.files},
            {"bytes", report.source_copies.bytes},
            {"unlinked", unlinked}}}}}};
    if (!report.ok()) {
      output["error"] = {{"code", "checks_failed"},
                         {"message", plural(errors, "vault error") + " found"}};
    }
    std::cout << output.dump() << '\n';
  } else if (!quiet || !report.ok()) {
    for (const auto& issue : report.issues) print_issue(issue);
    std::cout << "Checked " << plural(report.articles_checked, "article") << ": "
              << plural(errors, "error") << ", "
              << plural(report.count(kc::vault::IssueSeverity::warning), "warning") << ".\n"
              << "Source copies: " << plural(report.source_copies.files, "file") << ", "
              << megabytes(report.source_copies.bytes) << " in "
              << path_to_utf8(report.source_copies.directory);
    if (!report.source_copies.unlinked.empty()) {
      std::cout << " (" << report.source_copies.unlinked.size()
                << " not linked from any current article; kept for history)";
    }
    std::cout << ".\n";
  }
  return report.ok() ? 0 : 5;
}

int run_vault_reindex(const std::filesystem::path& project, const bool json_output, const bool quiet) {
  const auto result = kc::vault::VaultMaintenance(project).reindex();
  const auto complete = result.skipped.empty();
  if (json_output) {
    auto moved = nlohmann::json::array();
    for (const auto& item : result.moved) {
      moved.push_back({{"article_id", item.article_id.value},
                       {"from", path_to_utf8(item.from)},
                       {"to", path_to_utf8(item.to)}});
    }
    nlohmann::json output{{"ok", complete},
                          {"command", "vault reindex"},
                          {"result",
                           {{"reindexed", result.reindexed},
                            {"moved", moved},
                            {"skipped", issues_json(result.skipped)}}}};
    if (!complete) {
      output["error"] = {{"code", "reindex_incomplete"},
                         {"message", plural(result.skipped.size(), "article") +
                                         " kept the previous search entry"}};
    }
    std::cout << output.dump() << '\n';
  } else {
    for (const auto& issue : result.skipped) print_issue(issue);
    if (!quiet || !complete) {
      for (const auto& item : result.moved) {
        std::cout << "Recorded move: " << path_to_utf8(item.from) << " -> " << path_to_utf8(item.to) << '\n';
      }
      std::cout << "Reindexed " << plural(result.reindexed, "article");
      if (!complete) std::cout << "; skipped " << result.skipped.size();
      std::cout << ".\n";
    }
  }
  return complete ? 0 : 5;
}

}  // namespace kc::cli
