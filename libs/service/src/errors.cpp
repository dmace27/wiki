#include "errors.hpp"

#include "kc/compiler/compiler.hpp"
#include "kc/extraction/extractor.hpp"
#include "kc/import/source_importer.hpp"
#include "kc/models/language_model.hpp"
#include "kc/models/model_runner.hpp"
#include "kc/review/review_service.hpp"
#include "kc/search/search_index.hpp"
#include "kc/status/project_status.hpp"
#include "kc/storage/database.hpp"
#include "kc/vault/vault_writer.hpp"

#include <algorithm>
#include <initializer_list>

namespace kc::service {
namespace {

constexpr std::string_view unusable_project =
    "This folder's project settings can't be read. Check kc.json, or open another folder.";
constexpr std::string_view missing_note = "These notes aren't in the project anymore.";
constexpr std::string_view missing_proposal = "This article isn't waiting to be added anymore.";

bool contains(const std::string_view text, const std::string_view part) {
  return text.find(part) != std::string_view::npos;
}

/// Failures of the database or of an interrupted vault write can surface from
/// any library, with the same text inside.
ServiceError storage_failure(const std::string_view failure, const std::string& detail) {
  if (contains(detail, "recovery found newer user bytes") || contains(detail, "recovery needs attention")) {
    return {Code::conflict,
            "An article was edited while the app was writing it. Your version is safe. "
            "Open the project again to continue.",
            detail};
  }
  if (contains(detail, "database is locked") || contains(detail, "database is busy")) {
    return {Code::internal, "The project is busy with other work. Try again in a moment.", detail};
  }
  return {Code::internal, std::string(failure) + " Try again.", detail};
}

}  // namespace

std::string_view to_string(const Code code) {
  switch (code) {
    case Code::missing_project: return "missing_project";
    case Code::invalid_project: return "invalid_project";
    case Code::needs_setup: return "needs_setup";
    case Code::not_found: return "not_found";
    case Code::changed: return "changed";
    case Code::conflict: return "conflict";
    case Code::invalid_input: return "invalid_input";
    case Code::tool_missing: return "tool_missing";
    case Code::model_unavailable: return "model_unavailable";
    case Code::internal: return "internal";
  }
  return "internal";
}

ServiceError translate(const std::exception_ptr& error, const std::string_view failure) {
  const auto project = [](const std::exception& cause) {
    return ServiceError(Code::invalid_project, std::string(unusable_project), cause.what());
  };
  const auto say = [](const Code code, const std::string_view message, const std::exception& cause) {
    return ServiceError(code, std::string(message), cause.what());
  };
  const auto other = [&](const std::exception& cause) { return storage_failure(failure, cause.what()); };
  try {
    std::rethrow_exception(error);
  } catch (const ServiceError& cause) {
    return cause;
  } catch (const extraction::ExtractionError& cause) {
    using enum extraction::ExtractionErrorKind;
    switch (cause.kind()) {
      case invalid_project: return project(cause);
      case source_not_found: return say(Code::not_found, missing_note, cause);
      case invalid_state:
        if (contains(cause.what(), "during extraction")) {
          return say(Code::changed, "These notes changed while they were being read. Read them again.", cause);
        }
        break;
      case adapter_error:
        if (contains(cause.what(), "timed out")) {
          return say(Code::invalid_input,
                     "This PDF took too long to read. It may be damaged or very large.", cause);
        }
        return say(Code::invalid_input, "This PDF couldn't be read. It may be damaged or locked.", cause);
      case state_error: break;
    }
    return other(cause);
  } catch (const review::ReviewError& cause) {
    using enum review::ReviewErrorKind;
    switch (cause.kind()) {
      case invalid_project: return project(cause);
      case source_not_found: return say(Code::not_found, missing_note, cause);
      case page_not_found: return say(Code::not_found, "That page isn't in these notes anymore.", cause);
      case proposal_not_found: return say(Code::not_found, missing_proposal, cause);
      default: return other(cause);
    }
  } catch (const compiler::CompilerError& cause) {
    using enum compiler::CompilerErrorKind;
    switch (cause.kind()) {
      case invalid_project: return project(cause);
      case source_not_found: return say(Code::not_found, missing_note, cause);
      case invalid_state: return say(Code::changed, "These notes changed. Find concepts again.", cause);
      case model_failed: return say(Code::model_unavailable, "The writing model stopped answering.", cause);
      default: return other(cause);
    }
  } catch (const vault::VaultError& cause) {
    using enum vault::VaultErrorKind;
    switch (cause.kind()) {
      case invalid_project: return project(cause);
      case proposal_not_found: return say(Code::not_found, missing_proposal, cause);
      default: return other(cause);
    }
  } catch (const search::SearchError& cause) {
    return cause.kind() == search::SearchErrorKind::invalid_project ? project(cause) : other(cause);
  } catch (const status::StatusError& cause) {
    return cause.kind() == status::StatusErrorKind::invalid_project ? project(cause) : other(cause);
  } catch (const source_import::ImportError& cause) {
    return cause.kind() == source_import::ImportErrorKind::invalid_project ? project(cause) : other(cause);
  } catch (const models::ModelError& cause) {
    return cause.kind() == models::ModelErrorKind::invalid_project ? project(cause) : other(cause);
  } catch (const models::ModelAdapterError& cause) {
    return say(Code::model_unavailable, "The model stopped answering. Check that Ollama is running.", cause);
  } catch (const std::exception& cause) {
    return other(cause);
  } catch (...) {
    return {Code::internal, std::string(failure) + " Try again."};
  }
}

std::string explain_article_problem(const std::string_view detail) {
  const auto any = [&](const std::initializer_list<std::string_view> parts) {
    return std::ranges::any_of(parts, [&](const auto part) { return contains(detail, part); });
  };
  if (any({"article is missing", "article file is missing", "base article can"})) {
    return "This article's file isn't in the vault anymore. Put it back, or discard this one.";
  }
  if (any({"managed article content changed", "ownership markers", "managed markers", "managed start marker",
           "managed end marker"})) {
    return "You edited the part of this article that the app writes, so it can't be updated. Copy your "
           "changes out, then bring back an earlier version. It replaces the whole file.";
  }
  if (any({"frontmatter"})) {
    return "The properties at the top of this article were changed, so it can't be updated. Copy your own "
           "notes out, then bring back an earlier version. It replaces the whole file.";
  }
  if (any({"base revision", "base article revision", "evidence changed", "no longer matches", "compile again",
           "compile and review", "has not been reviewed", "canonical concept identity"})) {
    return "Your notes or the article changed after this was written. Discard it and write it again.";
  }
  if (any({"portable filename"})) {
    return "This title can't be a file name. Leave out / \\ < > : \" | ? * and a period at the end.";
  }
  if (any({"200 UTF-8 bytes", "line-break"})) return "This title is empty or too long.";
  if (any({"collision", "both use", "collides", "already belongs"})) {
    return "This title is too close to another article's. Choose a more specific one.";
  }
  if (any({"UTF-8"})) return "The file in the vault isn't saved as UTF-8. Save it again as UTF-8.";
  if (any({"SHA-256", "retained evidence", "citation page text"})) {
    return "A source page's files are missing or damaged, so its quotes can't be checked.";
  }
  return "This article can't be added as it is. Discard it and write it again.";
}

nlohmann::json error_json(const ServiceError& error) {
  nlohmann::json document{{"code", to_string(error.code())}, {"message", error.what()}};
  if (!error.detail().empty()) document["detail"] = error.detail();
  return document;
}

}  // namespace kc::service
