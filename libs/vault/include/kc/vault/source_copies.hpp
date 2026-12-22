#pragma once

#include "kc/domain/types.hpp"

#include <filesystem>
#include <string_view>

namespace kc::vault {

/// Naming of the source copies that articles link to in the vault's source
/// directory (`_sources` by default).
///
/// A copy is named after its source and the start of its SHA-256, such as
/// `Lecture Notes (3f9a12bc0d4e).pdf`. The name depends only on the
/// source's display name and exact bytes, so it never changes, two versions
/// of one source get different names, and every article that cites the same
/// bytes shares one copy. Copies made before readable names were introduced
/// are named `SRC_ID-VER_ID.pdf`; when one of those already exists, kc keeps
/// linking to it instead of making a second copy. See docs/VAULT_MAINTENANCE.md.

/// Extension of a source copy: the original file's, or one for its kind.
[[nodiscard]] std::filesystem::path source_copy_extension(
    std::string_view original_filename, domain::SourceKind kind);

/// The name kc used for every copy before readable names: `SRC-VER.ext`.
[[nodiscard]] std::filesystem::path legacy_source_copy_name(
    const domain::SourceId& source_id, const domain::SourceVersionId& version_id,
    const std::filesystem::path& extension);

/// The readable name: `<display name> (<12 hex digits of SHA-256>).ext`.
/// Characters that break paths or Obsidian links (`/\:*?"<>|#^[]%`), control
/// characters, and repeated whitespace become single spaces. The name part is
/// at most 80 bytes, never splits a UTF-8 character, and never starts with a
/// dot. A display name that ends in the extension does not repeat it.
[[nodiscard]] std::filesystem::path readable_source_copy_name(
    std::string_view display_name, const domain::Sha256& sha256,
    const std::filesystem::path& extension);

/// The vault-relative path that new links use: the legacy copy when it already
/// exists in `vault_root`, otherwise the readable name.
[[nodiscard]] std::filesystem::path choose_source_copy_path(
    const std::filesystem::path& vault_root, const domain::VaultConfig& config,
    const std::filesystem::path& legacy_name,
    const std::filesystem::path& readable_name);

}  // namespace kc::vault
