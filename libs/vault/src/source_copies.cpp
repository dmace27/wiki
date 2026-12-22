#include "kc/vault/source_copies.hpp"

#include "kc/domain/path.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <system_error>

namespace kc::vault {
namespace {

constexpr std::size_t max_name_bytes = 80U;
constexpr std::size_t hash_prefix_length = 12U;

bool is_replaced(const unsigned char byte) {
  constexpr std::string_view breaking = "/\\:*?\"<>|#^[]%";
  return byte < 0x20U || byte == 0x7fU || std::isspace(byte) != 0 ||
         breaking.find(static_cast<char>(byte)) != std::string_view::npos;
}

void trim(std::string& value) {
  const auto removable = [](const char character) {
    return character == ' ' || character == '.';
  };
  while (!value.empty() && removable(value.back())) value.pop_back();
  const auto first = std::ranges::find_if_not(value, removable);
  value.erase(value.begin(), first);
}

bool ends_with_ignoring_case(const std::string_view value, const std::string_view suffix) {
  if (suffix.empty() || value.size() < suffix.size()) return false;
  return std::ranges::equal(value.substr(value.size() - suffix.size()), suffix,
      [](const char left, const char right) {
        return std::tolower(static_cast<unsigned char>(left)) ==
               std::tolower(static_cast<unsigned char>(right));
      });
}

}  // namespace

std::filesystem::path source_copy_extension(const std::string_view original_filename,
                                            const domain::SourceKind kind) {
  auto extension = domain::path_from_utf8(std::string(original_filename)).extension();
  if (!extension.empty()) return extension;
  switch (kind) {
    case domain::SourceKind::pdf: return ".pdf";
    case domain::SourceKind::markdown: return ".md";
    case domain::SourceKind::text: return ".txt";
  }
  return ".txt";
}

std::filesystem::path legacy_source_copy_name(const domain::SourceId& source_id,
                                              const domain::SourceVersionId& version_id,
                                              const std::filesystem::path& extension) {
  return domain::path_from_utf8(source_id.value + "-" + version_id.value +
                                domain::path_to_utf8(extension));
}

std::filesystem::path readable_source_copy_name(const std::string_view display_name,
                                                const domain::Sha256& sha256,
                                                const std::filesystem::path& extension) {
  const auto extension_text = domain::path_to_utf8(extension);
  auto stem = display_name;
  if (ends_with_ignoring_case(stem, extension_text)) {
    stem.remove_suffix(extension_text.size());
  }

  std::string name;
  name.reserve(stem.size());
  for (const auto character : stem) {
    if (is_replaced(static_cast<unsigned char>(character))) {
      if (!name.empty() && name.back() != ' ') name.push_back(' ');
    } else {
      name.push_back(character);
    }
  }
  trim(name);
  if (name.size() > max_name_bytes) {
    auto end = max_name_bytes;
    // Back up over UTF-8 continuation bytes so no character is split.
    while (end > 0U && (static_cast<unsigned char>(name[end]) & 0xc0U) == 0x80U) --end;
    name.resize(end);
    trim(name);
  }
  if (name.empty()) name = "source";
  return domain::path_from_utf8(name + " (" + sha256.substr(0, hash_prefix_length) + ")" +
                                extension_text);
}

std::filesystem::path choose_source_copy_path(const std::filesystem::path& vault_root,
                                              const domain::VaultConfig& config,
                                              const std::filesystem::path& legacy_name,
                                              const std::filesystem::path& readable_name) {
  const auto legacy = config.source_directory / legacy_name;
  std::error_code error;
  // symlink_status keeps a legacy symlink visible, so the copy checks reject it.
  if (std::filesystem::exists(std::filesystem::symlink_status(vault_root / legacy, error))) {
    return legacy;
  }
  return config.source_directory / readable_name;
}

}  // namespace kc::vault
