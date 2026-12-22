#include "kc/storage/migration_location.hpp"

#include <system_error>

#if defined(__APPLE__)
#include <mach-o/dyld.h>

#include <cstdint>
#include <vector>
#endif

namespace kc::storage {

namespace {

/// Ask the operating system where the running image is; empty on failure.
std::filesystem::path platform_executable_path() {
#if defined(__APPLE__)
  std::uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);  // reports the required buffer size
  std::vector<char> buffer(size + 1U, '\0');
  if (_NSGetExecutablePath(buffer.data(), &size) == 0) {
    return std::filesystem::path(buffer.data());
  }
  return {};
#elif defined(__linux__)
  std::error_code error;
  auto path = std::filesystem::read_symlink("/proc/self/exe", error);
  return error ? std::filesystem::path{} : path;
#else
  return {};
#endif
}

}  // namespace

std::filesystem::path running_executable_path(const char* argv0) {
  auto path = platform_executable_path();
  if (path.empty() && argv0 != nullptr) {
    path = std::filesystem::absolute(argv0);
  }
  // Resolve symlinks such as ~/.local/bin/kc -> build/dev/apps/kc/kc, so the
  // lookup below is relative to the real binary, not to the link.
  std::error_code error;
  auto canonical = std::filesystem::weakly_canonical(path, error);
  return error ? path.lexically_normal() : canonical;
}

std::filesystem::path resolve_migration_directory(const std::filesystem::path& executable,
                                                  const std::filesystem::path& installed_relative,
                                                  const std::filesystem::path& source_fallback) {
  const auto installed = (executable.parent_path() / installed_relative).lexically_normal();
  std::error_code error;
  if (std::filesystem::is_directory(installed, error)) {
    return installed;
  }
  return source_fallback;
}

}  // namespace kc::storage
