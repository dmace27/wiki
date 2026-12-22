#pragma once

#include <filesystem>

namespace kc::storage {

/// Return the absolute, symlink-free path of the running executable.
///
/// `argv[0]` is not enough: when `kc` is started through PATH it holds only
/// "kc", and when it is started through a symlink it names the link. This asks
/// the operating system for the real image path (macOS `_NSGetExecutablePath`,
/// Linux `/proc/self/exe`) and resolves symlinks. If the platform query fails,
/// it falls back to `argv0` made absolute.
[[nodiscard]] std::filesystem::path running_executable_path(const char* argv0);

/// Choose the SQL migration directory for an executable.
///
/// An installed `kc` lives in `<prefix>/bin` and finds its migrations at
/// `<executable dir>/<installed_relative>`, normally `../share/kc/migrations`.
/// A development build has no such directory beside it, so the source tree's
/// `migrations/` (`source_fallback`) is used instead. The installed copy wins
/// whenever it exists, so an installed binary never depends on the checkout.
[[nodiscard]] std::filesystem::path resolve_migration_directory(
    const std::filesystem::path& executable, const std::filesystem::path& installed_relative,
    const std::filesystem::path& source_fallback);

}  // namespace kc::storage
