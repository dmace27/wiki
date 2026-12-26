#include "methods.hpp"

#include "concepts.hpp"
#include "suggestions.hpp"

#include "kc/domain/path.hpp"
#include "kc/domain/sha256.hpp"
#include "kc/import/pdf_producer.hpp"
#include "kc/import/source_importer.hpp"
#include "kc/review/review_service.hpp"
#include "kc/review/suggestion_check.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <utility>

namespace kc::service {
namespace {

// --- Pages ---------------------------------------------------------------------

std::string page_state(const StoredPage& page) {
  if (page.to_check) return "to_check";
  switch (page.status) {
    case domain::TextStatus::failed: return "failed";
    case domain::TextStatus::blank: return "blank";
    case domain::TextStatus::reviewed: return "checked";
    default: return "ready";
  }
}

/// "a", "a and b", or "a, b, and c".
std::string join(const std::vector<std::string>& items) {
  std::string joined;
  for (std::size_t index = 0; index < items.size(); ++index) {
    if (index != 0U) {
      joined += items.size() == 2U ? " and " : index + 1U == items.size() ? ", and " : ", ";
    }
    joined += items[index];
  }
  return joined;
}

/// Unmatched characters come one by one. Show the whole numbers they belong
/// to when the line has them, so "5" and "1" read as "51".
std::vector<std::string> numbers_in(const std::string& line, const std::vector<std::string>& unmatched) {
  const auto digit = [](const char character) { return character >= '0' && character <= '9'; };
  std::vector<std::string> numbers;
  for (std::size_t at = 0; at < line.size();) {
    if (!digit(line[at])) {
      ++at;
      continue;
    }
    auto end = at;
    // A decimal point belongs to the number only between digits.
    while (end < line.size() &&
           (digit(line[end]) || (line[end] == '.' && end + 1U < line.size() && digit(line[end + 1U])))) {
      ++end;
    }
    auto number = line.substr(at, end - at);
    const bool concerned = std::ranges::any_of(unmatched, [&](const std::string& character) {
      return number.find(character) != std::string::npos;
    });
    if (concerned && std::ranges::find(numbers, number) == numbers.end()) numbers.push_back(std::move(number));
    at = end;
  }
  return numbers;
}

std::vector<std::string> flag_reasons(const review::SuggestionFlag& flag, const std::string& line) {
  std::vector<std::string> reasons;
  std::vector<std::string> digits;
  std::vector<std::string> signs;
  for (const auto& character : flag.unmatched) {
    const bool is_digit = character.size() == 1U && std::isdigit(static_cast<unsigned char>(character[0])) != 0;
    (is_digit ? digits : signs).push_back(character);
  }
  const auto absent = [&](const std::string_view one, const std::string_view many,
                          const std::vector<std::string>& items) {
    if (items.empty()) return;
    reasons.push_back("The " + std::string(items.size() == 1U ? one : many) + " " + join(items) +
                      (items.size() == 1U ? " wasn't" : " weren't") + " in the first reading");
  };
  if (!digits.empty()) {
    const auto numbers = numbers_in(line, digits);
    absent("number", "numbers", numbers.empty() ? digits : numbers);
  }
  absent("sign", "signs", signs);
  if (!flag.swapped.empty()) reasons.emplace_back("The symbols may be swapped");
  if (!flag.words.empty()) {
    reasons.push_back("The " + std::string(flag.words.size() == 1U ? "word " : "words ") + join(flag.words) +
                      (flag.words.size() == 1U ? " looks" : " look") + " different in the first reading");
  }
  if (!flag.missing.empty()) {
    reasons.push_back(flag.missing.size() == 1U ? "A line may be missing after this one"
                                                : "Some lines may be missing after this one");
  }
  return reasons;
}

Json suggestion_json(const std::string& draft, const std::string& suggestion) {
  // With no first reading there is nothing to compare: every line would be
  // flagged, which says less than one honest note about the page.
  if (std::ranges::all_of(draft, [](const char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; })) {
    return {{"text", suggestion}, {"whole_page_unchecked", true}, {"flags", Json::array()}};
  }
  const auto check = review::check_suggestion(draft, suggestion);
  std::vector<std::string> lines;
  for (std::size_t start = 0; start <= suggestion.size();) {
    const auto end = std::min(suggestion.find('\n', start), suggestion.size());
    lines.push_back(suggestion.substr(start, end - start));
    start = end + 1U;
  }
  auto flags = Json::array();
  for (const auto& flag : check.flags) {
    auto read_as = flag.draft_lines;
    // A skipped line is what the reader needs to look for on the page.
    for (const auto& line : flag.missing) {
      if (std::ranges::find(read_as, line) == read_as.end()) read_as.push_back(line);
    }
    flags.push_back({{"line", flag.line},
                     {"reasons", flag_reasons(flag, flag.line <= lines.size() ? lines[flag.line - 1U] : "")},
                     {"read_as", read_as}});
  }
  for (const auto line : check.unchecked.lines) {
    const std::string reason = "This line was too long to compare";
    const auto found = std::ranges::find_if(flags, [&](const Json& flag) { return flag["line"] == line; });
    if (found != flags.end()) {
      (*found)["reasons"].push_back(reason);
    } else {
      flags.push_back({{"line", line}, {"reasons", {reason}}, {"read_as", Json::array()}});
    }
  }
  // JSON iterators don't model the ranges concepts.
  std::sort(flags.begin(), flags.end(), [](const Json& left, const Json& right) {
    return left["line"].get<std::size_t>() < right["line"].get<std::size_t>();
  });
  return {{"text", suggestion},
          {"whole_page_unchecked", check.unchecked.page || check.unchecked.draft_lines != 0U},
          {"flags", std::move(flags)}};
}

/// Cached images are kc's own files; a missing one leaves the page without a
/// picture rather than making the note unreadable.
void add_image(Json& page, const Project& project, const std::string& image_path) {
  if (image_path.empty()) return;
  const auto image = project.root / domain::path_from_utf8(image_path);
  std::error_code error;
  if (domain::is_within(project.cache(), image) && std::filesystem::is_regular_file(image, error)) {
    page["image_path"] = domain::path_to_utf8(image);
  }
}

Json page_json(const Project& project, const StoredPage& page, const std::string* suggestion) {
  Json item{{"page_id", page.id.value},
            {"page_number", page.number},
            {"text", page.text},
            {"text_sha256", page.text_sha256},
            {"state", page_state(page)}};
  add_image(item, project, page.image_path);
  if (suggestion != nullptr) item["suggestion"] = suggestion_json(page.text, *suggestion);
  return item;
}

// --- Import --------------------------------------------------------------------

std::string lowercase_extension(const std::filesystem::path& path) {
  auto extension = path.extension().string();
  std::ranges::transform(extension, extension.begin(),
                         [](const unsigned char character) { return static_cast<char>(std::tolower(character)); });
  return extension;
}

/// The active note whose newest version has exactly this file's bytes. The
/// importer would make a second note; the app treats it as the same one.
std::optional<NoteVersion> find_imported(const Project& project, const std::string& sha256) {
  auto database = project.read_state();
  Statement rows(database,
                 "SELECT s.source_id FROM sources s JOIN source_versions v ON v.source_id = s.source_id "
                 "WHERE s.archived_at IS NULL AND v.sha256 = ? AND v.rowid = "
                 "(SELECT MAX(l.rowid) FROM source_versions l WHERE l.source_id = s.source_id) "
                 "ORDER BY s.rowid LIMIT 1",
                 {sha256});
  if (!rows.next()) return std::nullopt;
  return find_note(database, rows.text(0));
}

bool has_checked_pages(const Project& project, const NoteVersion& note) {
  auto database = project.read_state();
  return std::ranges::any_of(read_pages(database, note.version), [](const StoredPage& page) {
    return page.status == domain::TextStatus::reviewed;
  });
}

Json import_file(const Project& project, source_import::SourceImporter& importer, const std::string& path,
                 const bool handwritten) {
  Json result{{"path", path}, {"already_imported", false}, {"looks_handwritten", false}};
  const auto file = domain::path_from_utf8(path);
  const auto extension = lowercase_extension(file);
  try {
    std::error_code error;
    if (!std::filesystem::is_regular_file(file, error)) {
      result["error"] = std::filesystem::is_directory(file, error)
                            ? "It's a folder. Add the files inside it instead."
                            : "The file isn't there anymore.";
      return result;
    }
    if (extension != ".pdf" && extension != ".md" && extension != ".markdown" && extension != ".txt") {
      result["error"] = "Only PDF, Markdown, and text files can be added.";
      return result;
    }
    // Text files are never handwriting, even when dropped together with scans.
    const bool as_handwriting = handwritten && extension == ".pdf";
    if (const auto known = find_imported(project, domain::sha256_file(file))) {
      result["note_id"] = known->id.value;
      result["already_imported"] = true;
      if (as_handwriting && !known->handwritten) {
        // Reading as handwriting starts every page over. Never do that to
        // pages the user already checked.
        if (has_checked_pages(project, *known)) {
          result["error"] = "You already checked pages of these notes, so they stay as typed notes.";
        } else {
          static_cast<void>(importer.import_file(file, {.source_id = known->id, .handwritten = true}));
        }
      }
      result["looks_handwritten"] = !known->handwritten && !as_handwriting && extension == ".pdf" &&
                                    source_import::handwriting_app_producer(file).has_value();
      return result;
    }
    const auto imported = importer.import_file(file, {.source_id = std::nullopt, .handwritten = as_handwriting});
    result["note_id"] = imported.source.source_id.value;
    result["looks_handwritten"] = imported.handwriting_app_producer.has_value();
  } catch (const source_import::ImportError& error) {
    if (error.kind() == source_import::ImportErrorKind::invalid_project) throw;
    result["error"] = error.kind() == source_import::ImportErrorKind::invalid_input
                          ? "Its text isn't saved as UTF-8. Save it again as UTF-8, then add it."
                      : error.kind() == source_import::ImportErrorKind::unavailable_input
                          ? "The file can't be read. Check that you're allowed to open it."
                          : "The project couldn't save it. Try again.";
  } catch (const std::exception&) {
    // Reported for this file alone: the others may still work.
    result["error"] = "The file can't be read. Check that you're allowed to open it.";
  }
  return result;
}

}  // namespace

Json import_notes(const Request& request) {
  const auto project = request.project();
  const auto paths = request.texts("paths");
  const auto handwritten = request.flag("handwritten");
  source_import::SourceImporter importer(project.root);
  auto files = Json::array();
  for (const auto& path : paths) files.push_back(import_file(project, importer, path, handwritten));
  return {{"files", std::move(files)}};
}

Json note_pages(const Request& request) {
  const auto project = request.project();
  auto database = project.read_state();
  const auto note = find_note(database, request.text("note_id"));
  const auto stored = read_pages(database, note.version);
  const auto suggestions = read_suggestions(project, note, stored);
  auto pages = Json::array();
  for (const auto& page : stored) {
    const auto found = suggestions.find(page.number);
    pages.push_back(page_json(project, page, found == suggestions.end() ? nullptr : &found->second));
  }
  return {{"note_id", note.id.value}, {"version_id", note.version.value}, {"name", note.name},
          {"pages", std::move(pages)}};
}

Json save_page(const Request& request) {
  const auto project = request.project();
  const auto number = request.number("page_number");
  const auto page_id = request.text("page_id");
  const auto expected = request.text("expected_text_sha256");
  const auto text = request.text("text");
  const bool blank =
      std::ranges::all_of(text, [](const char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; });
  if (text.find('\0') != std::string::npos) {
    throw ServiceError(Code::invalid_input, "The text contains a character that can't be saved.");
  }
  const auto current = [&] {
    auto database = project.read_state();
    const auto note = find_note(database, request.text("note_id"));
    auto pages = read_pages(database, note.version, number);
    if (pages.empty()) {
      throw ServiceError(Code::not_found, "That page isn't in these notes anymore.");
    }
    return std::pair{note, std::move(pages.front())};
  };
  const ServiceError moved_on(Code::changed, "This page changed since you opened it. Read it again before saving.");
  const auto is_expected = [&](const StoredPage& page) {
    return page.id.value == page_id && page.text_sha256 == expected;
  };
  const auto [note, before] = current();
  if (!is_expected(before)) throw moved_on;
  try {
    // The library checks both again under the write lock.
    const review::ReviewService service(project.root);
    static_cast<void>(blank ? service.mark_page_blank(note.id, number, domain::PageId{page_id}, expected)
                            : service.correct_page_text(note.id, number, text, domain::PageId{page_id}, expected));
  } catch (const review::ReviewError& error) {
    if (error.kind() == review::ReviewErrorKind::invalid_state && !is_expected(current().second)) throw moved_on;
    throw;
  }
  clean_folders(project, note.id);
  return {{"page", page_json(project, current().second, nullptr)}};
}

Json note_concepts(const Request& request) {
  const auto project = request.project();
  auto database = project.read_state();
  const auto note = find_note(database, request.text("note_id"));
  const auto saved = load_concepts(project, note.id);
  if (!saved) return {{"found", false}, {"stale", false}, {"incomplete", false}, {"concepts", Json::array()}};
  return {{"found", true},
          {"stale", saved->list.source_version_id != note.version},
          {"incomplete", !saved->complete || saved->skipped_pending_pages},
          {"version_id", saved->list.source_version_id.value},
          {"concepts", concepts_json(database, saved->list.concepts)}};
}

Json show_page(const Request& request) {
  const auto project = request.project();
  auto database = project.read_state();
  Statement row(database,
                "SELECT p.page_id, s.source_id, s.display_name, p.page_number, p.image_path, p.text "
                "FROM source_pages p JOIN source_versions v ON v.source_version_id = p.source_version_id "
                "JOIN sources s ON s.source_id = v.source_id WHERE p.page_id = ?",
                {request.text("page_id")});
  if (!row.next()) throw ServiceError(Code::not_found, "That page isn't in the project anymore.");
  Json page{{"page_id", row.text(0)},
            {"note_id", row.text(1)},
            {"note_name", note_name(row.text(2))},
            {"page_number", row.integer(3)},
            {"text", row.text(5)}};
  add_image(page, project, row.text(4));
  return page;
}

}  // namespace kc::service
