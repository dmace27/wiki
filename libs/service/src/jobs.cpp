#include "methods.hpp"

#include "concepts.hpp"
#include "ollama.hpp"
#include "suggestions.hpp"

#include "kc/compiler/compiler.hpp"
#include "kc/domain/concept.hpp"
#include "kc/extraction/extractor.hpp"
#include "kc/review/review_service.hpp"

#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

namespace kc::service {
namespace {

void emit_progress(const Emit& emit, const std::size_t done, const std::optional<std::size_t> total,
                   const std::string& label = {}) {
  Json event{{"event", "progress"}, {"done", done}, {"total", nullptr}};
  if (total) event["total"] = *total;
  if (!label.empty()) event["label"] = label;
  emit(event);
}

std::string page_label(const std::vector<std::uint32_t>& pages) {
  if (pages.empty()) return {};
  if (pages.size() == 1U) return "Page " + std::to_string(pages.front());
  return "Pages " + std::to_string(pages.front()) + "–" + std::to_string(pages.back());
}

/// Whether a program can be started by name, as execvp would.
bool on_path(const std::string& program) {
  const auto* variable = std::getenv("PATH");
  const std::string search = variable == nullptr ? "/usr/bin:/bin" : variable;
  for (std::size_t start = 0; start <= search.size();) {
    const auto end = std::min(search.find(':', start), search.size());
    const auto directory = search.substr(start, end - start);
    if (!directory.empty() && ::access((directory + "/" + program).c_str(), X_OK) == 0) return true;
    start = end + 1U;
  }
  return false;
}

std::unique_ptr<extraction::OcrProvider> make_typed_ocr(const Request& request, const Project& project) {
  if (request.dependencies.ocr) return request.dependencies.ocr();
  const auto& ocr = project.config.providers.ocr;
  try {
    return extraction::make_local_ocr_provider(ocr.default_provider, ocr.language);
  } catch (const extraction::AdapterError& error) {
    throw ServiceError(Code::tool_missing, "The text recognition chosen in kc.json isn't available.",
                       error.what());
  }
}

extraction::Extractor make_extractor(const Request& request, const Project& project) {
  auto pdf = request.dependencies.pdf ? request.dependencies.pdf()
                                      : std::make_unique<extraction::PopplerPdfAdapter>();
  auto handwriting = request.dependencies.ocr
                         ? request.dependencies.ocr()
                         : extraction::make_handwriting_ocr_provider(project.config.providers.ocr.language);
  return {project.root, std::move(pdf), make_typed_ocr(request, project), std::move(handwriting)};
}

std::unique_ptr<models::OllamaLanguageModel> make_model(const Request& request, domain::OllamaConfig config,
                                                        const std::string& name) {
  config.model = name;
  return std::make_unique<models::OllamaLanguageModel>(std::move(config), request.dependencies.http);
}

std::string suggestion_problem(const std::string& detail) {
  if (detail.find("changed") != std::string::npos) return "The page changed while the model was reading it.";
  if (detail.find("no image") != std::string::npos) return "The page has no picture to read.";
  if (detail.find("cut off") != std::string::npos) return "The page has more text than the model can write at once.";
  if (detail.find("HTTP request failed") != std::string::npos) return "The page model didn't answer in time.";
  return "The page model couldn't read this page.";
}

std::string writing_problem(const compiler::BulkCompileItem& item) {
  using enum compiler::CompilerErrorKind;
  switch (item.error_kind.value_or(state_error)) {
    case invalid_concept: return explain_article_problem(item.error);
    case no_evidence: return "No usable page matched this title. Try the wording in your notes.";
    case model_failed: return "The writing model didn't answer in time.";
    case invalid_state: return "The notes changed while this was being written.";
    case validation_failed:
      // The article itself may be the problem, or the model's answer.
      if (item.error.find("article") != std::string::npos || item.error.find("evidence") != std::string::npos) {
        return explain_article_problem(item.error);
      }
      return "The model's text didn't match your notes, so it wasn't kept. Try again.";
    default: return "The article couldn't be saved. Try again.";
  }
}

}  // namespace

Json read_note(const Request& request, const Emit& emit) {
  const auto project = request.project();
  const auto retry_failed = request.flag("retry_failed");
  std::optional<NoteVersion> note;
  std::vector<StoredPage> before;
  bool typed_reading = false;
  {
    auto database = project.read_state();
    note = find_note(database, request.text("note_id"));
    before = read_pages(database, note->version);
    typed_reading = Statement(database,
                              "SELECT 1 FROM source_pages WHERE source_version_id = ? AND is_current = 1 "
                              "AND force_ocr = 0 LIMIT 1",
                              {note->version.value})
                        .next();
  }
  // Marked as handwriting only after it was read as typed text.
  const bool start_over = note->handwritten && typed_reading;
  if (start_over && std::ranges::any_of(before, [](const StoredPage& page) {
        return page.status == domain::TextStatus::reviewed;
      })) {
    throw ServiceError(Code::conflict,
                       "You already checked pages of these notes, so they can't be read again as handwriting.");
  }
  const bool is_pdf = note->kind == domain::SourceKind::pdf;
  if (is_pdf && !request.dependencies.pdf && (before.empty() || start_over) &&
      !(on_path("pdftoppm") && on_path("pdftotext"))) {
    throw ServiceError(Code::tool_missing,
                       "Reading PDFs needs Poppler. Install it with: brew install poppler");
  }

  auto extractor = make_extractor(request, project);
  extractor.on_progress([&](const extraction::ExtractionProgress& progress) {
    emit_progress(emit, progress.done, progress.total,
                  progress.page_number == 0U ? "" : page_label({progress.page_number}));
  });
  // Pages become images first, all in one step of unknown length.
  if (is_pdf) emit_progress(emit, 0U, std::nullopt, "Opening the PDF");
  const auto result = retry_failed && !before.empty() && !start_over
                          ? extractor.retry_failed_pages(note->id)
                          : extractor.extract(note->id, start_over);
  clean_folders(project, note->id);
  return {{"pages", result.pages.size()}, {"failed", result.failed_pages}};
}

Json suggest_pages(const Request& request, const Emit& emit) {
  const auto project = request.project();
  std::optional<NoteVersion> note;
  std::vector<StoredPage> pages;
  {
    auto database = project.read_state();
    note = find_note(database, request.text("note_id"));
    pages = read_pages(database, note->version);
  }
  if (count_without_suggestion(project, *note, pages) == 0U) return {{"suggested", 0}, {"failed", 0}};
  const auto& ollama = project.config.providers.llm.ollama;
  require_model(request.http(), ollama, ollama.vision_model);

  std::size_t suggested = 0;
  std::size_t failed = 0;
  bool gave_up = false;
  {
    const FolderLock lock(project, note->id);
    if (!lock.held()) {
      throw ServiceError(Code::conflict, "These pages are already being transcribed.");
    }
    const review::ReviewService service(project.root);
    const auto folder = prepare_folder(project, service, *note, pages);
    if (!folder) return {{"suggested", 0}, {"failed", 0}};

    std::vector<std::uint32_t> waiting;
    if (const auto exported = review::read_export_folder(*folder)) {
      for (const auto& page : exported->pages) {
        const auto current = std::ranges::find(pages, page.page_number, &StoredPage::number);
        if (!page.has_suggestion && current != pages.end() && current->needs_person()) {
          waiting.push_back(page.page_number);
        }
      }
    }
    std::size_t done = 0;
    const auto progress = [&] {
      emit_progress(emit, done, waiting.size(), done < waiting.size() ? page_label({waiting[done]}) : "");
    };
    progress();
    const auto model = make_model(request, ollama, ollama.vision_model);
    static_cast<void>(service.suggest_exported_pages(
        note->id, *folder, *model, [&](const review::PageSuggestionResult& result) {
          using Outcome = review::SuggestionOutcome;
          if (result.outcome == Outcome::not_needed || result.outcome == Outcome::already_suggested) {
            // A draft can change while an earlier page is being transcribed.
            // Only advance for pages included in the original progress total.
            if (done < waiting.size() && waiting[done] == result.page_number) {
              ++done;
              progress();
            }
            return;
          }
          if (result.outcome == Outcome::not_attempted) {
            ++failed;
            gave_up = true;
            return;
          }
          Json item{{"event", "item"},
                    {"page_number", result.page_number},
                    {"outcome", review::to_string(result.outcome)}};
          if (result.outcome == Outcome::suggested) ++suggested;
          if (result.outcome == Outcome::failed) {
            ++failed;
            item["error"] = suggestion_problem(result.error.value_or(""));
          }
          emit(item);
          done = std::min(done + 1U, waiting.size());
          progress();
        }));
  }
  clean_folders(project, note->id);
  if (gave_up) {
    throw ServiceError(Code::model_unavailable,
                       "The page model stopped answering. Finished pages are saved, so you can start again.");
  }
  return {{"suggested", suggested}, {"failed", failed}};
}

Json find_concepts(const Request& request, const Emit& emit) {
  const auto project = request.project();
  std::optional<NoteVersion> note;
  std::vector<models::DiscoveryPage> readable;
  {
    auto database = project.read_state();
    note = find_note(database, request.text("note_id"));
    for (const auto& page : read_pages(database, note->version)) {
      const bool usable = !page.needs_person() && page.status != domain::TextStatus::blank;
      if (usable && !page.text.empty()) readable.push_back({page.number, page.text});
    }
  }
  if (readable.empty()) {
    throw ServiceError(Code::invalid_input, "Check at least one page first. Articles are only written from checked pages.");
  }
  const auto& ollama = project.config.providers.llm.ollama;
  require_model(request.http(), ollama, ollama.model);

  // The same split the compiler makes, to know the total in advance.
  std::vector<std::string> labels;
  for (const auto& window : compiler::discovery_windows(std::move(readable))) {
    std::vector<std::uint32_t> numbers;
    for (const auto& page : window) numbers.push_back(page.page_number);
    labels.push_back(page_label(numbers));
  }
  std::size_t done = 0;
  const auto progress = [&] {
    emit_progress(emit, done, labels.size(), done < labels.size() ? labels[done] : "");
  };
  progress();
  compiler::Compiler compiler(project.root, make_model(request, ollama, ollama.model));
  const auto result = compiler.discover_concepts(note->id, [&](const compiler::DiscoveryWindow&) {
    done = std::min(done + 1U, labels.size());
    progress();
  });

  const bool any_answer = std::ranges::any_of(result.windows, [](const compiler::DiscoveryWindow& window) {
    return window.status == domain::ModelRunStatus::completed;
  });
  if (!any_answer) {
    throw ServiceError(Code::model_unavailable,
                       "The writing model gave no usable answer. Try again, or choose another model in Settings.",
                       result.windows.empty() ? "" : result.windows.front().error.value_or(""));
  }
  if (!result.complete()) {
    // Part of a list is worth keeping, but never at the cost of a full one.
    const auto saved = load_concepts(project, note->id);
    const bool keep = saved && saved->complete && saved->list.source_version_id == result.source_version_id;
    if (!keep) save_concepts(project, result);
    throw ServiceError(Code::model_unavailable,
                       "Some pages couldn't be searched. Find concepts again to include them.");
  }
  save_concepts(project, result);
  return {{"concepts", result.concepts.size()}};
}

Json write_articles(const Request& request, const Emit& emit) {
  const auto project = request.project();
  const auto titles = request.texts("titles");
  const domain::SourceVersionId version{request.text("version_id")};
  if (titles.empty()) throw ServiceError(Code::invalid_input, "Choose at least one article to write.");
  std::optional<NoteVersion> note;
  {
    auto database = project.read_state();
    note = find_note(database, request.text("note_id"));
  }
  if (note->version != version) {
    throw ServiceError(Code::changed, "These notes have a newer version. Find concepts again.");
  }

  const auto identity = [](const std::string& title) -> std::string {
    try {
      return domain::concept_identity_key(title);
    } catch (const std::invalid_argument&) {
      return title;  // The compiler explains what is wrong with it.
    }
  };
  std::map<std::string, compiler::ConceptCandidate> found;
  if (const auto saved = load_concepts(project, note->id); saved && saved->list.source_version_id == version) {
    for (const auto& entry : saved->list.concepts) found.emplace(identity(entry.title), entry);
  }
  std::vector<compiler::ConceptCandidate> chosen;
  std::map<std::string, bool> seen;
  for (const auto& title : titles) {
    const auto key = identity(title);
    // Writing one concept twice would replace the first article.
    if (!seen.emplace(key, true).second) continue;
    const auto known = found.find(key);
    // Discovery supplies evidence pages. A typed title has to match page
    // text before the model can use the note as evidence.
    chosen.push_back({.title = title,
                      .pages = known == found.end() ? std::vector<std::uint32_t>{} : known->second.pages,
                      .require_text_match = known == found.end() || known->second.pages.empty()});
  }

  const auto& ollama = project.config.providers.llm.ollama;
  require_model(request.http(), ollama, ollama.model);
  std::size_t done = 0;
  std::size_t written = 0;
  std::size_t failed = 0;
  bool gave_up = false;
  bool changed = false;
  const auto progress = [&] {
    emit_progress(emit, done, chosen.size(), done < chosen.size() ? chosen[done].title : "");
  };
  progress();
  compiler::Compiler compiler(project.root, make_model(request, ollama, ollama.model));
  static_cast<void>(compiler.compile_concepts(
      note->id, chosen, version, [&](const compiler::BulkCompileItem& result) {
        using Outcome = compiler::BulkCompileOutcome;
        if (result.outcome == Outcome::not_attempted) {
          ++failed;
          gave_up = true;
          return;
        }
        Json item{{"event", "item"}, {"title", result.title}, {"outcome", compiler::to_string(result.outcome)}};
        if (result.result) item["proposal_id"] = result.result->proposal_id.value;
        if (result.open_proposal_id) item["proposal_id"] = result.open_proposal_id->value;
        if (result.outcome == Outcome::proposed) ++written;
        if (result.outcome == Outcome::failed) {
          ++failed;
          changed = changed || result.error_kind == compiler::CompilerErrorKind::invalid_state;
          item["error"] = writing_problem(result);
        }
        emit(item);
        ++done;
        progress();
      }));
  if (changed) {
    throw ServiceError(Code::changed, "These notes changed while articles were being written. Find concepts again.");
  }
  if (gave_up) {
    throw ServiceError(Code::model_unavailable,
                       "The writing model stopped answering. Finished articles are saved, so you can start again.");
  }
  return {{"written", written}, {"failed", failed}};
}

}  // namespace kc::service
