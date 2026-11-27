#include "kc/domain/text.hpp"

#include <utf8proc.h>

#include <cctype>
#include <string>

namespace kc::domain {
bool is_valid_source_text(const std::string_view text) {
  std::size_t offset = 0;
  while (offset < text.size()) {
    utf8proc_int32_t scalar = 0;
    const auto length = utf8proc_iterate(
        reinterpret_cast<const utf8proc_uint8_t*>(text.data() + offset),
        static_cast<utf8proc_ssize_t>(text.size() - offset), &scalar);
    if (length <= 0 || scalar == 0) return false;
    offset += static_cast<std::size_t>(length);
  }
  return true;
}
bool matches_stored_quote(const std::string_view text, const std::string_view quote) {
  if (text == quote) return true;
  // Older proposals stored a single-space rendering of the original span.
  std::string normalized;
  normalized.reserve(text.size());
  bool pending_space = false;
  for (const auto character : text) {
    if (std::isspace(static_cast<unsigned char>(character))) {
      pending_space = !normalized.empty();
      continue;
    }
    if (pending_space) {
      normalized.push_back(' ');
      pending_space = false;
    }
    normalized.push_back(character);
  }
  return normalized == quote;
}

}  // namespace kc::domain
