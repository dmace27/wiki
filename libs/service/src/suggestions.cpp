#include "suggestions.hpp"

#include "kc/domain/id.hpp"
#include "kc/domain/sha256.hpp"
#include "kc/domain/text.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <fstream>
#include <iterator>

namespace kc::service {
namespace {

std::filesystem::path app_folders(const Project& project, const domain::SourceId& note) {
  return project.cache() / "app-review" / note.value;
}

const review::ExportFolderPage* find_exported(const review::ExportFolder& folder, const StoredPage& page) {
  const auto found = std::ranges::find_if(folder.pages, [&](const auto& exported) {
    return exported.page_id == page.id && exported.draft_text_sha256 == page.text_sha256;
  });
  return found == folder.pages.end() ? nullptr : &*found;
}

/// The newest folder the app made in this project about this version.
std::optional<review::ExportFolder> newest_app_folder(const Project& project, const NoteVersion& note) {
  std::optional<review::ExportFolder> newest;
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(app_folders(project, note.id), error)) {
    if (entry.is_symlink() || !entry.is_directory()) continue;
    auto folder = review::read_export_folder(entry.path());
    if (!folder || folder->source_id != note.id || folder->source_version_id != note.version) continue;
    // Folders are named by ULID, so names sort by age.
    if (!newest || folder->directory.filename() > newest->directory.filename()) newest = std::move(folder);
  }
  return newest;
}

/// The last exported folder, if it is about this version of the note.
std::optional<review::ExportFolder> current_folder(const Project& project, const NoteVersion& note) {
  auto folder = review::find_export_folder(project.root, project.config, note.id);
  if (folder && folder->source_version_id != note.version) folder.reset();
  // The record holds an absolute path. After the project was moved or copied
  // it names nothing, or the other copy's folder; use this project's own.
  auto own = newest_app_folder(project, note);
  if (own && (!folder || own->directory.filename() == folder->directory.filename())) return own;
  return folder;
}

/// Someone may be correcting the draft by hand with the command line. The
/// page model skips such a page, so it can't get a suggestion there.
bool draft_edited(const review::ExportFolderPage& page) {
  std::error_code error;
  return !std::filesystem::is_regular_file(page.text_path, error) ||
         domain::sha256_file(page.text_path) != page.draft_text_sha256;
}

bool covers(const review::ExportFolder& folder, const std::vector<StoredPage>& pages) {
  return std::ranges::all_of(pages, [&](const StoredPage& page) {
    if (!page.needs_person()) return true;
    const auto* exported = find_exported(folder, page);
    return exported != nullptr && (exported->has_suggestion || !draft_edited(*exported));
  });
}

void remove_finished_folders(const Project& project, const domain::SourceId& note_id) {
  const auto parent = app_folders(project, note_id);
  if (!std::filesystem::is_directory(parent)) return;
  auto database = project.read_state();
  const auto note = find_note(database, note_id.value);
  const auto pages = read_pages(database, note.version);
  const auto current = current_folder(project, note);
  for (const auto& entry : std::filesystem::directory_iterator(parent)) {
    if (entry.is_symlink() || !entry.is_directory()) continue;
    const auto folder = review::read_export_folder(entry.path());
    const bool waiting = folder && std::ranges::any_of(pages, [&](const StoredPage& page) {
      return page.needs_person() && find_exported(*folder, page) != nullptr;
    });
    const bool in_use = current && std::filesystem::equivalent(current->directory, entry.path());
    // `kc status` names the current folder, so a reviewer may have typed in
    // one that was replaced since. Keep that work while its pages wait.
    const bool edited = folder && std::ranges::any_of(folder->pages, draft_edited);
    if (!waiting || (!in_use && !edited)) std::filesystem::remove_all(entry.path());
  }
  std::error_code ignored;
  std::filesystem::remove(parent, ignored);  // Only succeeds once it is empty.
}

}  // namespace

std::map<std::uint32_t, std::string> read_suggestions(const Project& project, const NoteVersion& note,
                                                      const std::vector<StoredPage>& pages) {
  std::map<std::uint32_t, std::string> suggestions;
  if (std::ranges::none_of(pages, &StoredPage::needs_person)) return suggestions;
  const auto folder = current_folder(project, note);
  if (!folder) return suggestions;
  for (const auto& page : pages) {
    if (!page.needs_person()) continue;
    const auto* exported = find_exported(*folder, page);
    if (exported == nullptr || !exported->has_suggestion) continue;
    std::ifstream input(exported->suggestion_path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(input), {}};
    // "[illegible]" alone is not better than what was read before.
    if (domain::is_valid_source_text(text) && review::has_readable_text(text)) {
      suggestions.emplace(page.number, std::move(text));
    }
  }
  return suggestions;
}

std::size_t count_without_suggestion(const Project& project, const NoteVersion& note,
                                     const std::vector<StoredPage>& pages) {
  if (std::ranges::none_of(pages, &StoredPage::needs_person)) return 0;
  const auto folder = current_folder(project, note);
  return static_cast<std::size_t>(std::ranges::count_if(pages, [&](const StoredPage& page) {
    if (!page.needs_person() || page.image_path.empty()) return false;
    const auto* exported = folder ? find_exported(*folder, page) : nullptr;
    return exported == nullptr || !exported->has_suggestion;
  }));
}

FolderLock::FolderLock(const Project& project, const domain::SourceId& note) {
  const auto directory = project.cache() / "app-review";
  std::filesystem::create_directories(directory);
  file_ = ::open((directory / (note.value + ".lock")).c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW,
                 0600);
  held_ = file_ >= 0 && ::flock(file_, LOCK_EX | LOCK_NB) == 0;
}

FolderLock::~FolderLock() {
  if (file_ >= 0) ::close(file_);
}

std::optional<std::filesystem::path> prepare_folder(const Project& project,
                                                    const review::ReviewService& service,
                                                    const NoteVersion& note,
                                                    const std::vector<StoredPage>& pages) {
  if (std::ranges::none_of(pages, &StoredPage::needs_person)) return std::nullopt;
  const auto previous = current_folder(project, note);
  if (previous && covers(*previous, pages)) return previous->directory;
  const auto directory = app_folders(project, note.id) / domain::generate_prefixed_ulid("");
  const auto exported = service.export_pending_pages(note.id, directory);
  if (exported.pages.empty()) return std::nullopt;
  if (previous) review::copy_matching_suggestions(previous->directory, directory);
  return directory;
}

void clean_folders(const Project& project, const domain::SourceId& note) noexcept {
  try {
    std::error_code error;
    if (!std::filesystem::exists(app_folders(project, note), error)) return;
    const FolderLock lock(project, note);
    if (lock.held()) remove_finished_folders(project, note);
  } catch (...) {
    // The next save or job tries again.
  }
}

}  // namespace kc::service
