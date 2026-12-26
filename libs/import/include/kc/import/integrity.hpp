#pragma once

#include "kc/domain/path.hpp"
#include "kc/domain/text.hpp"
#include "kc/import/sha256.hpp"

#include <map>
#include <stdexcept>
#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace kc::source_import {
/// One operation owns this cache. Always check ownership and the expected
/// digest for each reference, even when several citations share a PDF.
class RetainedFiles {
 public:
  void verify(const std::filesystem::path& owner, const std::filesystem::path& file,
              std::string_view digest) {
    if (!domain::is_within(owner, file)) {
      throw std::invalid_argument("retained evidence path escapes its storage root");
    }
    if (!std::filesystem::is_regular_file(file)) {
      throw std::invalid_argument("retained evidence file is missing or unreadable");
    }
    if (digest.empty() || hash(file) != digest) {
      throw std::invalid_argument("retained evidence does not match its recorded SHA-256; restore it or re-extract uncited pages");
    }
  }

 private:
#ifndef _WIN32
  struct Stamp {
    dev_t device;
    ino_t inode;
    off_t size;
    time_t changed;
    long nanos;
    bool operator==(const Stamp&) const = default;
  };

  static Stamp stamp(const std::filesystem::path& file) {
    struct stat info {};
    if (::stat(file.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) {
      throw std::invalid_argument("retained evidence file is missing or unreadable");
    }
#ifdef __APPLE__
    const auto changed = info.st_ctimespec;
#else
    const auto changed = info.st_ctim;
#endif
    return {info.st_dev, info.st_ino, info.st_size, changed.tv_sec, changed.tv_nsec};
  }
  std::map<std::filesystem::path, std::pair<Stamp, std::string>> hashes_;
#endif

  std::string hash(const std::filesystem::path& file) {
#ifdef _WIN32
    // Without a reliable change stamp, retain the full verification.
    return sha256_file(file);
#else
    const auto before = stamp(file);
    const auto found = hashes_.find(file);
    if (found != hashes_.end() && found->second.first == before) return found->second.second;
    auto digest = sha256_file(file);
    if (stamp(file) != before) {
      throw std::invalid_argument("retained evidence changed during verification");
    }
    hashes_.insert_or_assign(file, std::pair{before, digest});
    return digest;
#endif
  }
};

/// Validate physical evidence against its owning directory and recorded hash.
/// Legacy images without a digest require re-extraction, never silent trust.
inline void verify_retained_file(const std::filesystem::path& owner,
                                 const std::filesystem::path& file,
                                 const std::string_view digest) {
  RetainedFiles{}.verify(owner, file, digest);
}
}  // namespace kc::source_import
