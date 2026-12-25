#pragma once

#include "project.hpp"

#include "kc/review/review_service.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <string>

namespace kc::service {

/// Suggestions live in an export folder: the one `kc review extraction
/// --export-dir` wrote last, or one the app made for itself in the cache.
/// Nothing here ever deletes or overwrites a folder the app did not make.

/// The note's usable suggestions by page number. A suggestion counts only
/// while its page still waits for a person and has the exact text it was
/// made from.
[[nodiscard]] std::map<std::uint32_t, std::string> read_suggestions(
    const Project& project, const NoteVersion& note, const std::vector<StoredPage>& pages);

/// How many waiting pages with an image the page model has not looked at yet.
[[nodiscard]] std::size_t count_without_suggestion(const Project& project, const NoteVersion& note,
                                                   const std::vector<StoredPage>& pages);

/// Exclusive use of a note's app-made folders, held while the page model
/// works. The lock ends with the process, however it ends.
class FolderLock {
 public:
  FolderLock(const Project& project, const domain::SourceId& note);
  ~FolderLock();
  FolderLock(const FolderLock&) = delete;
  FolderLock& operator=(const FolderLock&) = delete;
  [[nodiscard]] bool held() const noexcept { return held_; }

 private:
  int file_{-1};
  bool held_{false};
};

/// The folder to work in: the last exported one if it still covers every
/// waiting page, otherwise a new app-made one that starts with the suggestions
/// that still match. Returns nothing when no page waits. Needs the lock.
[[nodiscard]] std::optional<std::filesystem::path> prepare_folder(
    const Project& project, const review::ReviewService& service, const NoteVersion& note,
    const std::vector<StoredPage>& pages);

/// Remove app-made folders in which nothing waits anymore, and unfinished or
/// replaced ones. Skips quietly when the lock is taken: whoever holds it
/// cleans up. Never fails, because leftovers only cost disk space.
void clean_folders(const Project& project, const domain::SourceId& note) noexcept;

}  // namespace kc::service
