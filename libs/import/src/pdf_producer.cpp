#include "kc/import/pdf_producer.hpp"

#include "kc/domain/text.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <vector>

namespace kc::source_import {
namespace {

/// Longest metadata value read. Real producer strings are well under this.
constexpr std::size_t maximum_value_bytes = 1024;

/// Apps whose PDFs are almost always handwriting, matched case-insensitively.
constexpr std::array<std::string_view, 12> handwriting_apps{
    "goodnotes", "notability", "noteshelf", "collanote", "nebo",    "flexcil",
    "zoomnotes", "penultimate", "remarkable", "supernote", "xournal", "rnote"};

std::string lowercase(std::string_view text) {
  std::string result(text);
  std::ranges::transform(result, result.begin(), [](const unsigned char character) {
    return static_cast<char>(std::tolower(character));
  });
  return result;
}

/// Append one Unicode code point as UTF-8.
void append_utf8(std::string& output, const std::uint32_t code_point) {
  if (code_point < 0x80U) {
    output.push_back(static_cast<char>(code_point));
  } else if (code_point < 0x800U) {
    output.push_back(static_cast<char>(0xC0U | (code_point >> 6U)));
    output.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
  } else if (code_point < 0x10000U) {
    output.push_back(static_cast<char>(0xE0U | (code_point >> 12U)));
    output.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
    output.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
  } else {
    output.push_back(static_cast<char>(0xF0U | (code_point >> 18U)));
    output.push_back(static_cast<char>(0x80U | ((code_point >> 12U) & 0x3FU)));
    output.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
    output.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
  }
}

std::uint32_t byte_at(const std::string_view bytes, const std::size_t index) {
  return static_cast<unsigned char>(bytes[index]);
}

/// Decode a PDF text string's bytes: UTF-16BE after a byte order mark,
/// otherwise PDFDocEncoding, which matches Latin-1 for the names we look for.
std::string decode_text_string(const std::string_view bytes) {
  std::string output;
  if (bytes.size() >= 2U && static_cast<unsigned char>(bytes[0]) == 0xFEU &&
      static_cast<unsigned char>(bytes[1]) == 0xFFU) {
    for (std::size_t index = 2; index + 1U < bytes.size(); index += 2U) {
      std::uint32_t unit = byte_at(bytes, index) << 8U | byte_at(bytes, index + 1U);
      if (unit >= 0xD800U && unit < 0xDC00U && index + 3U < bytes.size()) {
        const std::uint32_t low = byte_at(bytes, index + 2U) << 8U | byte_at(bytes, index + 3U);
        if (low >= 0xDC00U && low < 0xE000U) {
          unit = 0x10000U + ((unit - 0xD800U) << 10U) + (low - 0xDC00U);
          index += 2U;
        }
      }
      // A lone surrogate cannot be encoded; replace it.
      append_utf8(output, unit >= 0xD800U && unit < 0xE000U ? 0xFFFDU : unit);
    }
    return output;
  }
  for (const auto byte : bytes) append_utf8(output, static_cast<unsigned char>(byte));
  return output;
}

/// Parse a literal string `( ... )` starting at `text[0]`, with nested
/// parentheses and backslash escapes. Returns nothing if it does not end.
std::optional<std::string> parse_literal_string(const std::string_view text) {
  std::string bytes;
  int depth = 0;
  for (std::size_t index = 0; index < text.size() && index < maximum_value_bytes; ++index) {
    const char character = text[index];
    if (character == '\\' && index + 1U < text.size()) {
      const char escaped = text[++index];
      switch (escaped) {
        case 'n': bytes.push_back('\n'); break;
        case 'r': bytes.push_back('\r'); break;
        case 't': bytes.push_back('\t'); break;
        case 'b': bytes.push_back('\b'); break;
        case 'f': bytes.push_back('\f'); break;
        case '\r': case '\n': break;  // A line continuation.
        default:
          if (escaped >= '0' && escaped <= '7') {
            // Up to three octal digits.
            unsigned value = static_cast<unsigned>(escaped - '0');
            for (int digit = 0; digit < 2 && index + 1U < text.size() && text[index + 1U] >= '0' &&
                                text[index + 1U] <= '7';
                 ++digit) {
              value = value * 8U + static_cast<unsigned>(text[++index] - '0');
            }
            bytes.push_back(static_cast<char>(value & 0xFFU));
          } else {
            bytes.push_back(escaped);
          }
      }
      continue;
    }
    if (character == '(') {
      if (depth++ == 0) continue;
    } else if (character == ')') {
      if (--depth == 0) return bytes;
    }
    bytes.push_back(character);
  }
  return std::nullopt;
}

/// Parse a hexadecimal string `< ... >` starting at `text[0]`.
std::optional<std::string> parse_hex_string(const std::string_view text) {
  std::string bytes;
  int pending = -1;
  for (std::size_t index = 1; index < text.size() && index < maximum_value_bytes * 2U; ++index) {
    const auto character = static_cast<unsigned char>(text[index]);
    if (character == '>') {
      if (pending >= 0) bytes.push_back(static_cast<char>(pending << 4));
      return bytes;
    }
    if (std::isspace(character)) continue;
    if (!std::isxdigit(character)) return std::nullopt;
    const int value = std::isdigit(character) ? character - '0' : std::tolower(character) - 'a' + 10;
    if (pending < 0) {
      pending = value;
    } else {
      bytes.push_back(static_cast<char>((pending << 4) | value));
      pending = -1;
    }
  }
  return std::nullopt;
}

/// Read the string value after a dictionary key such as `/Producer`.
std::optional<std::string> dictionary_value(const std::string_view after_key) {
  std::size_t start = 0;
  while (start < after_key.size() && std::isspace(static_cast<unsigned char>(after_key[start]))) {
    ++start;
  }
  if (start >= after_key.size()) return std::nullopt;
  const auto rest = after_key.substr(start);
  if (rest.front() == '(') {
    if (auto bytes = parse_literal_string(rest)) return decode_text_string(*bytes);
  } else if (rest.front() == '<' && !rest.starts_with("<<")) {
    if (auto bytes = parse_hex_string(rest)) return decode_text_string(*bytes);
  }
  return std::nullopt;
}

/// Read an XMP value written as an element (`<pdf:Producer>v</pdf:Producer>`)
/// or an attribute (`pdf:Producer="v"`). XMP is UTF-8 already.
std::optional<std::string> xmp_value(const std::string_view after_name) {
  std::size_t start = 0;
  char terminator = '<';
  if (after_name.starts_with(">")) {
    start = 1;
  } else if (after_name.starts_with("=\"") || after_name.starts_with("='")) {
    terminator = after_name[1];
    start = 2;
  } else {
    return std::nullopt;
  }
  const auto end = after_name.find(terminator, start);
  if (end == std::string_view::npos || end - start > maximum_value_bytes) return std::nullopt;
  return std::string(after_name.substr(start, end - start));
}

bool names_handwriting_app(const std::string& value) {
  const auto lower = lowercase(value);
  if (std::ranges::any_of(handwriting_apps, [&](const std::string_view app) {
        return lower.find(app) != std::string::npos;
      })) {
    return true;
  }
  // iPad note apps export through iOS's PDF writer. macOS writes the same
  // name for any printed document, so only the iOS form counts.
  return lower.find("quartz pdfcontext") != std::string::npos &&
         (lower.starts_with("ios") || lower.find("ipados") != std::string::npos);
}

/// Make a value safe to print and store: valid UTF-8 on one line.
std::optional<std::string> printable(std::string value) {
  if (!domain::is_valid_source_text(value)) return std::nullopt;
  std::ranges::replace_if(
      value, [](const unsigned char character) { return character < 0x20U; }, ' ');
  return value;
}

}  // namespace

std::optional<std::string> handwriting_app_producer_in(const std::string_view pdf_bytes) {
  struct Key {
    std::string_view name;
    bool xmp;
  };
  // An XMP name also matches its closing tag; the text after that is not a
  // value that names an app, so it is harmless.
  constexpr std::array<Key, 4> keys{{{"/Producer", false},
                                     {"/Creator", false},
                                     {"pdf:Producer", true},
                                     {"xmp:CreatorTool", true}}};
  for (const auto& key : keys) {
    for (auto position = pdf_bytes.find(key.name); position != std::string_view::npos;
         position = pdf_bytes.find(key.name, position + 1U)) {
      const auto after = pdf_bytes.substr(position + key.name.size());
      // `/Creator` must not match a longer name such as `/CreatorTool`.
      if (!key.xmp && !after.empty() && std::isalnum(static_cast<unsigned char>(after.front()))) {
        continue;
      }
      auto value = key.xmp ? xmp_value(after) : dictionary_value(after);
      if (!value) continue;
      if (names_handwriting_app(*value)) return printable(std::move(*value));
    }
  }
  return std::nullopt;
}

std::optional<std::string> handwriting_app_producer(const std::filesystem::path& pdf_path) {
  // Metadata is usually near the start (XMP) or the end (the trailer's info
  // dictionary). Read overlapping chunks so a value split by a chunk boundary
  // is still seen whole in the next chunk.
  constexpr std::size_t chunk_bytes = 1U << 20U;
  constexpr std::size_t overlap_bytes = 4U * maximum_value_bytes;
  std::ifstream input(pdf_path, std::ios::binary);
  if (!input) return std::nullopt;
  std::string buffer;
  std::vector<char> chunk(chunk_bytes);
  while (input) {
    input.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    const auto read = static_cast<std::size_t>(input.gcount());
    if (read == 0U) break;
    buffer.append(chunk.data(), read);
    if (auto producer = handwriting_app_producer_in(buffer)) return producer;
    if (buffer.size() > overlap_bytes) buffer.erase(0, buffer.size() - overlap_bytes);
  }
  return std::nullopt;
}

}  // namespace kc::source_import
